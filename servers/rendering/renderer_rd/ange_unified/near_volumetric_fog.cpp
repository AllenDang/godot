#include "near_volumetric_fog.h"
#include "world_volumetric_shafts.h"

#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/near_volumetric_accum.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/near_volumetric_inject.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"

namespace {
using Textures = RendererRD::TextureStorage;
struct ViewParams {
	float inv_projection[16], camera[16], previous_vp[16], previous_view[16];
	RendererEnvironmentStorage::HeightFogData fog;
	float cascade[3][4], cloud[4], cloud_origin[4], wind_time[4], screen[4], settings[4], volume[4];
	uint32_t grid[4];
	float zbin[4], terrain_rect[4], terrain_heights[4];
};
StringName shaft_target(uint64_t frame) {
	return (frame & 1) ? SNAME("shaft_odd") : SNAME("shaft_even");
}
RID sampled_texture(RID texture, Textures::DefaultRDTexture fallback) {
	return texture.is_valid() ? texture : Textures::get_singleton()->texture_rd_get_default(fallback);
}
RD::Uniform sampled(int binding, RID sampler, RID texture) {
	return RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, binding, Vector<RID>({ sampler, texture }));
}
} //namespace

struct NearVolumetricFog::Programs {
	NearVolumetricInjectShaderRD inject;
	NearVolumetricAccumShaderRD accum;
	RID noise;
	RID inject_version, accum_version, pipeline[6], params, linear, repeat, nearest, shadow_linear, shadow_nearest;
	Programs() {
		RD *rd = RD::get_singleton();
		const String fp16 = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		inject.initialize(Vector<String>({
				fp16 + "#define NO_LOCAL_LIGHTS\n",
				fp16 + "#define QUARTER_SHAFT\n",
				fp16 + "#define FROXEL_NO_OVERFLOW\n#define FROXEL_OMNI_ONLY\n",
				fp16 + "#define FROXEL_NO_OVERFLOW\n",
				fp16,
		}));
		accum.initialize(Vector<String>({ fp16 }));
		inject_version = inject.version_create();
		accum_version = accum.version_create();
		pipeline[0] = rd->compute_pipeline_create(inject.version_get_shader(inject_version, 0));
		pipeline[1] = rd->compute_pipeline_create(inject.version_get_shader(inject_version, 1));
		pipeline[2] = rd->compute_pipeline_create(inject.version_get_shader(inject_version, 2));
		pipeline[3] = rd->compute_pipeline_create(inject.version_get_shader(inject_version, 3));
		pipeline[4] = rd->compute_pipeline_create(inject.version_get_shader(inject_version, 4));
		pipeline[5] = rd->compute_pipeline_create(accum.version_get_shader(accum_version, 0));
		params = rd->uniform_buffer_create(sizeof(ViewParams));
		RD::SamplerState s;
		nearest = rd->sampler_create(s);
		s.min_filter = s.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		linear = rd->sampler_create(s);
		s.repeat_u = s.repeat_v = s.repeat_w = RD::SAMPLER_REPEAT_MODE_REPEAT;
		repeat = rd->sampler_create(s);
		RD::SamplerState sh;
		sh.enable_compare = true;
		sh.compare_op = RD::COMPARE_OP_GREATER;
		shadow_nearest = rd->sampler_create(sh);
		sh.min_filter = sh.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		shadow_linear = rd->sampler_create(sh);
	}
	~Programs() {
		if (noise.is_valid()) RD::get_singleton()->free_rid(noise);
		inject.version_free(inject_version);
		accum.version_free(accum_version);
		for (RID rid : { params, linear, repeat, nearest, shadow_linear, shadow_nearest }) {
			RD::get_singleton()->free_rid(rid);
		}
	}
};

NearVolumetricFog::~NearVolumetricFog() {
	if (programs) {
		memdelete(programs);
	}
}

int NearVolumetricFog::mode(RenderSceneBuffersRD *rb) {
	if (!rb) {
		return 0;
	}
	if (rb->has_texture(SNAME("near_volumetric"), SNAME("integrated"))) {
		return 2;
	}
	return rb->has_texture(SNAME("near_volumetric"), shaft_target(0)) ? 1 : 0;
}
RID NearVolumetricFog::texture(RenderSceneBuffersRD *rb, bool shaft) {
	const StringName name = shaft && rb ? shaft_target(RSG::rasterizer->get_frame_number()) : SNAME("integrated");
	if (rb && rb->has_texture(SNAME("near_volumetric"), name)) {
		return rb->get_texture(SNAME("near_volumetric"), name);
	}
	return Textures::get_singleton()->texture_rd_get_default(shaft ? Textures::DEFAULT_RD_TEXTURE_WHITE : Textures::DEFAULT_RD_TEXTURE_3D_BLACK);
}
bool NearVolumetricFog::ultra(RenderSceneBuffersRD *rb) {
	return mode(rb) == 2 && rb->get_texture_format(SNAME("near_volumetric"), SNAME("integrated")).depth == ULTRA_DEPTH;
}

void NearVolumetricFog::configure(RenderSceneBuffersRD *rb, int requested, bool dense) {
	if (requested == mode(rb) && dense == ultra(rb)) {
		return;
	}
	rb->clear_context(SNAME("near_volumetric"));
	if (!requested) {
		return;
	}
	RD::TextureFormat f;
	f.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	if (requested == 2) {
		f.width = dense ? ULTRA_WIDTH : WIDTH;
		f.height = dense ? ULTRA_HEIGHT : HEIGHT;
		f.depth = dense ? ULTRA_DEPTH : DEPTH;
		f.texture_type = RD::TEXTURE_TYPE_3D;
		f.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		rb->create_texture_from_format(SNAME("near_volumetric"), SNAME("history_even"), f);
		rb->create_texture_from_format(SNAME("near_volumetric"), SNAME("history_odd"), f);
		rb->create_texture_from_format(SNAME("near_volumetric"), SNAME("integrated"), f);
	} else {
		const Size2i size = rb->get_internal_size();
		f.width = (size.x + 3) / 4;
		f.height = (size.y + 3) / 4;
		f.format = RD::DATA_FORMAT_R16G16_SFLOAT;
		rb->create_texture_from_format(SNAME("near_volumetric"), shaft_target(0), f);
		rb->create_texture_from_format(SNAME("near_volumetric"), shaft_target(1), f);
	}
}

void NearVolumetricFog::dispatch(RenderDataRD *data, History &history, const Inputs &input, const RendererSceneRenderImplementation::AngeUnifiedParamsUBO &lighting, double time, uint64_t frame) {
	Ref<RenderSceneBuffersRD> rb = data->render_buffers;
	const int active = mode(rb.ptr());
	if (!active) {
		return;
	}
	if (!programs) {
		programs = memnew(Programs);
	}
	auto &p = *programs;
	RD *rd = RD::get_singleton();
	auto *lights = RendererRD::LightStorage::get_singleton();
	auto *storage = RendererEnvironmentStorage::get_singleton();
	auto *cache = UniformSetCacheRD::get_singleton();
	const auto settings = storage->environment_get_volumetric_light(data->environment);
	const auto clouds = storage->environment_get_cloud_plate(data->environment);
	const auto &camera = data->scene_data->cam_transform;
	const Projection proj = data->scene_data->get_cam_projection();
	const Size2i size = rb->get_internal_size();
	ViewParams u{};
	using M = RendererRD::MaterialStorage;
	M::store_camera(proj.inverse(), u.inv_projection);
	M::store_transform(camera, u.camera);
	M::store_camera(history.previous_view_projection, u.previous_vp);
	M::store_transform(history.previous_camera.affine_inverse(), u.previous_view);
	u.fog = storage->environment_get_height_fog_data(data->environment);
	memcpy(u.cascade, lighting.gi_cascade_origin_inv_step, sizeof(u.cascade));
	memcpy(u.grid, lighting.capsule_and_zbin_counts, sizeof(u.grid));
	memcpy(u.zbin, lighting.zbin_depth_params, sizeof(u.zbin));
	memcpy(u.terrain_rect, lighting.fog_terrain_rect, sizeof(u.terrain_rect));
	memcpy(u.terrain_heights, lighting.fog_terrain_heights, sizeof(u.terrain_heights));
	const RID plate = RenderSceneDataRD::cloud_plate_resources(data->environment, u.cloud, u.cloud_origin);
	u.wind_time[0] = clouds.wind.x;
	u.wind_time[1] = clouds.wind.y;
	u.wind_time[2] = float(time);
	const Vector4 wind = storage->environment_get_weather(data->environment).wind;
	if (wind.w > 0) {
		const Vector2 drift = HemioctCloudCache::wind_offset(data->environment, wind, time);
		u.wind_time[0] = drift.x;
		u.wind_time[1] = drift.y;
		u.wind_time[2] = 1.0f;
	}
	u.wind_time[3] = float(frame % 4096);
	u.screen[0] = size.x;
	u.screen[1] = size.y;
	u.screen[2] = data->scene_data->cam_orthogonal;
	u.screen[3] = data->directional_light_count;
	u.settings[0] = settings.intensity;
	const bool dense = ultra(rb.ptr());
	const int width = dense ? ULTRA_WIDTH : WIDTH;
	const int height = dense ? ULTRA_HEIGHT : HEIGHT;
	u.volume[0] = dense ? ULTRA_DISTANCE : MAX_DISTANCE;
	u.volume[1] = dense ? ULTRA_DEPTH : DEPTH;
	u.volume[2] = settings.extinction_scale;
	u.volume[3] = settings.anisotropy < -0.9f ? u.fog.options[3] : settings.anisotropy;
	u.settings[1] = history.environment == data->environment && history.frame + 1 == frame ? (dense ? 0.25f : settings.temporal_weight) : 1.0f;
	u.settings[2] = input.quarter_depth.is_valid() ? 1.0f : (input.previous_depth.is_valid() ? 2.0f : 0.0f);
	u.settings[3] = input.irradiance.is_valid() ? lighting.gi_params0[0] : 0.0f;
	const int depth = dense ? ULTRA_DEPTH : DEPTH;
	const int wg_cnt_x = (width + 7) / 8;
	const int wg_cnt_y = (height + 3) / 4;
	const int wg_cnt_z = (depth + 3) / 4;
	uint32_t vol_light_count = 0u;
	uint32_t vol_spot_count = 0u;
	int lit_min_x = wg_cnt_x, lit_min_y = wg_cnt_y, lit_min_z = wg_cnt_z;
	int lit_max_x = -1, lit_max_y = -1, lit_max_z = -1;
	if (active == 2 && u.grid[3] > 0u && u.fog.control[3] > 0.0f && data->lights) {
		const Transform3D inv_cam = camera.affine_inverse();
		const float froxel_far = u.volume[0];
		const float slice_log_step = Math::log2(2.0f * froxel_far) / float(depth);
		const bool ortho = data->scene_data->cam_orthogonal;
		const float p00 = Math::abs(proj.columns[0][0]);
		const float p11 = Math::abs(proj.columns[1][1]);
		const float p20 = proj.columns[0][0] < 0.0f ? -proj.columns[2][0] : proj.columns[2][0];
		const float p21 = proj.columns[1][1] < 0.0f ? -proj.columns[2][1] : proj.columns[2][1];
		const float len_l = Math::sqrt(p00 * p00 + (1.0f + p20) * (1.0f + p20));
		const float len_r = Math::sqrt(p00 * p00 + (1.0f - p20) * (1.0f - p20));
		const float len_b = Math::sqrt(p11 * p11 + (1.0f + p21) * (1.0f + p21));
		const float len_t = Math::sqrt(p11 * p11 + (1.0f - p21) * (1.0f - p21));
		for (uint32_t i = 0; i < data->lights->size(); ++i) {
			const RID li = (*data->lights)[i];
			const RID base = lights->light_instance_get_base_light(li);
			const RSE::LightType ltype = lights->light_get_type(base);
			if (ltype != RSE::LIGHT_OMNI && ltype != RSE::LIGHT_SPOT) {
				continue;
			}
			if (lights->light_get_param(base, RSE::LIGHT_PARAM_VOLUMETRIC_FOG_ENERGY) <= 0.0f) {
				continue;
			}
			const float range = lights->light_get_param(base, RSE::LIGHT_PARAM_RANGE);
			if (range <= 0.0f) {
				continue;
			}
			const Vector3 vp = inv_cam.xform(lights->light_instance_get_base_transform(li).origin);
			const float neg_z = -vp.z;
			if (neg_z + range < 0.0f) {
				continue;
			}
			const float reach = froxel_far + range;
			if (ortho) {
				if (neg_z > reach) {
					continue;
				}
			} else {
				if (vp.length_squared() > reach * reach) {
					continue;
				}
				// Exact conservative 4-plane view-space frustum sphere test.
				const float r_pad = range * 1.02f;
				if (p00 * vp.x + (1.0f + p20) * neg_z < -r_pad * len_l ||
						-p00 * vp.x + (1.0f - p20) * neg_z < -r_pad * len_r ||
						p11 * vp.y + (1.0f + p21) * neg_z < -r_pad * len_b ||
						-p11 * vp.y + (1.0f - p21) * neg_z < -r_pad * len_t) {
					continue;
				}
			}
			++vol_light_count;
			if (ltype == RSE::LIGHT_SPOT) {
				++vol_spot_count;
			}
			// Compute exact conservative 3D froxel workgroup AABB for this light sphere.
			const float dist_c = ortho ? neg_z : vp.length();
			const float d_min = MAX(0.0f, dist_c - range);
			const float d_max = MIN(froxel_far, dist_c + range);
			const int k0 = (d_min <= 0.5f) ? 0 : MAX(0, int(Math::floor(Math::log2(d_min * 2.0f) / slice_log_step)) - 1);
			const int k1 = MIN(depth - 1, int(Math::ceil(Math::log2(MAX(d_max, 0.5f) * 2.0f) / slice_log_step)) + 1);
			int lx0 = 0, lx1 = wg_cnt_x - 1, ly0 = 0, ly1 = wg_cnt_y - 1;
			const float r_box = range * 1.03f;
			if (ortho || neg_z > r_box + 0.05f) {
				float min_u = 1.0f, max_u = 0.0f, min_v = 1.0f, max_v = 0.0f;
				for (int c = 0; c < 8; ++c) {
					const float cx = vp.x + ((c & 1) ? r_box : -r_box);
					const float cy = vp.y + ((c & 2) ? r_box : -r_box);
					const float cz = vp.z + ((c & 4) ? r_box : -r_box);
					const Vector4 clip = proj.xform(Vector4(cx, cy, cz, 1.0f));
					if (clip.w <= 1e-5f) {
						min_u = 0.0f;
						max_u = 1.0f;
						min_v = 0.0f;
						max_v = 1.0f;
						break;
					}
					const float inv_w = 0.5f / clip.w;
					const float cu = clip.x * inv_w + 0.5f;
					const float cv = clip.y * inv_w + 0.5f;
					min_u = MIN(min_u, cu);
					max_u = MAX(max_u, cu);
					min_v = MIN(min_v, cv);
					max_v = MAX(max_v, cv);
				}
				const int fx0 = CLAMP(int(Math::floor(min_u * float(width))) - 1, 0, width - 1);
				const int fx1 = CLAMP(int(Math::ceil(max_u * float(width))) + 1, 0, width - 1);
				const int fy0 = CLAMP(int(Math::floor(min_v * float(height))) - 1, 0, height - 1);
				const int fy1 = CLAMP(int(Math::ceil(max_v * float(height))) + 1, 0, height - 1);
				lx0 = fx0 / 8;
				lx1 = fx1 / 8;
				ly0 = fy0 / 4;
				ly1 = fy1 / 4;
			}
			lit_min_x = MIN(lit_min_x, lx0);
			lit_min_y = MIN(lit_min_y, ly0);
			lit_min_z = MIN(lit_min_z, k0 / 4);
			lit_max_x = MAX(lit_max_x, lx1);
			lit_max_y = MAX(lit_max_y, ly1);
			lit_max_z = MAX(lit_max_z, k1 / 4);
		}
	}
	const bool has_froxel_local_lights = (vol_light_count > 0u);
	const bool split_lit_box = has_froxel_local_lights &&
			(lit_min_x > 0 || lit_min_y > 0 || lit_min_z > 0 ||
					lit_max_x < wg_cnt_x - 1 || lit_max_y < wg_cnt_y - 1 || lit_max_z < wg_cnt_z - 1);
	u.terrain_rect[0] = float(split_lit_box ? lit_min_x : 0);
	u.terrain_rect[1] = float(split_lit_box ? lit_min_y : 0);
	u.terrain_rect[2] = float(split_lit_box ? lit_min_z : 0);
	u.terrain_rect[3] = split_lit_box ? float(lit_max_x) : -1.0f;
	u.terrain_heights[0] = float(split_lit_box ? lit_max_y : 0);
	u.terrain_heights[1] = float(split_lit_box ? lit_max_z : 0);
	RID atlas_tex = (active == 2 && has_froxel_local_lights && data->shadow_atlas.is_valid()) ? lights->shadow_atlas_get_texture(data->shadow_atlas) : RID();
	if (atlas_tex.is_valid()) {
		const RD::TextureFormat af = rd->texture_get_format(atlas_tex);
		u.terrain_heights[2] = 1.0f / float(MAX(af.width, 1u));
		u.terrain_heights[3] = 1.0f / float(MAX(af.height, 1u));
	} else {
		u.terrain_heights[2] = 0.0f;
		u.terrain_heights[3] = 0.0f;
	}
	rd->buffer_update(p.params, 0, sizeof(u), &u);

	const int lit_variant = (vol_light_count <= 16u) ? (vol_spot_count == 0u ? 2 : 3) : 4;
	const int variant = active == 1 ? 1 : (has_froxel_local_lights ? lit_variant : 0);
	const RID directional = data->directional_light_count ? lights->directional_shadow_get_texture() : RID();
	const RID target = texture(rb.ptr(), active == 1);
	RID history_prev, history_curr;
	auto build_inject_set = [&](int p_var, bool p_with_lights) -> RID {
		const RID sh = p.inject.version_get_shader(p.inject_version, p_var);
		LocalVector<RD::Uniform> uniforms;
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p.params));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()));
		uniforms.push_back(sampled(2, dense ? p.shadow_linear : p.shadow_nearest, sampled_texture(directional, Textures::DEFAULT_RD_TEXTURE_DEPTH)));
		uniforms.push_back(sampled(3, p.linear, plate));
		uniforms.push_back(sampled(14, p.nearest, HemioctCloudCache::weather_probe(data->environment)));
		if (active == 1) {
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 4, target));
			history_prev = rb->get_texture(SNAME("near_volumetric"), shaft_target(frame ^ 1));
			uniforms.push_back(sampled(6, p.linear, history_prev));
			uniforms.push_back(sampled(5, p.nearest, sampled_texture(input.quarter_depth.is_valid() ? input.quarter_depth : input.previous_depth, Textures::DEFAULT_RD_TEXTURE_BLACK)));
		} else {
			history_curr = rb->get_texture(SNAME("near_volumetric"), (frame & 1) ? SNAME("history_odd") : SNAME("history_even"));
			history_prev = rb->get_texture(SNAME("near_volumetric"), (frame & 1) ? SNAME("history_even") : SNAME("history_odd"));
			uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 4, history_curr));
			uniforms.push_back(sampled(5, p.linear, history_prev));
			uniforms.push_back(sampled(6, p.repeat, HemioctCloudCache::erosion_texture()));
			uniforms.push_back(sampled(7, p.linear, sampled_texture(input.irradiance, Textures::DEFAULT_RD_TEXTURE_3D_BLACK)));
			if (p_with_lights) {
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8, input.grid));
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, lights->get_omni_light_buffer()));
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 12, lights->get_spot_light_buffer()));
				uniforms.push_back(sampled(13, dense ? p.shadow_linear : p.shadow_nearest, sampled_texture(atlas_tex, Textures::DEFAULT_RD_TEXTURE_DEPTH)));
			}
			if (dense && !p.noise.is_valid()) p.noise = WorldVolumetricShafts::create_blue_noise();
			uniforms.push_back(sampled(15, p.nearest, sampled_texture(p.noise, Textures::DEFAULT_RD_TEXTURE_BLACK)));
		}
		return cache->get_cache_vec(sh, 0, uniforms);
	};
	const RID set_main = build_inject_set(split_lit_box ? 0 : variant, !split_lit_box && has_froxel_local_lights);
	const RID set_lit = split_lit_box ? build_inject_set(lit_variant, true) : RID();
	const char *label = dense ? "NearVolumetric/Ultra/" : active == 2 ? "NearVolumetric/High/" : "NearVolumetric/Balanced/";
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp(String(label) + "begin");
	}
	auto list = rd->compute_list_begin();
	if (active == 1) {
		rd->compute_list_bind_compute_pipeline(list, p.pipeline[1]);
		rd->compute_list_bind_uniform_set(list, set_main, 0);
		rd->compute_list_dispatch(list, (size.x + 31) / 32, (size.y + 31) / 32, 1);
	} else if (split_lit_box) {
		// Disjoint 3D workgroup split in one compute list (0 barriers, 0 overlap):
		// unlit froxels run at full occupancy (NO_LOCAL_LIGHTS), lit AABB runs lean OMNI/NO_OVERFLOW.
		rd->compute_list_bind_compute_pipeline(list, p.pipeline[0]);
		rd->compute_list_bind_uniform_set(list, set_main, 0);
		rd->compute_list_dispatch(list, wg_cnt_x, wg_cnt_y, wg_cnt_z);
		rd->compute_list_bind_compute_pipeline(list, p.pipeline[lit_variant]);
		rd->compute_list_bind_uniform_set(list, set_lit, 0);
		rd->compute_list_dispatch(list, uint32_t(lit_max_x - lit_min_x + 1), uint32_t(lit_max_y - lit_min_y + 1), uint32_t(lit_max_z - lit_min_z + 1));
	} else {
		rd->compute_list_bind_compute_pipeline(list, p.pipeline[variant]);
		rd->compute_list_bind_uniform_set(list, set_main, 0);
		rd->compute_list_dispatch(list, wg_cnt_x, wg_cnt_y, wg_cnt_z);
	}
	rd->compute_list_end();
	if (active == 2) {
		if (profile) {
			rd->capture_timestamp("NearVolumetric/High/injected");
		}
		RID accum_set = cache->get_cache(p.accum.version_get_shader(p.accum_version, 0), 0,
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p.params),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, target), RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 2, history_curr));
		list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, p.pipeline[5]);
		rd->compute_list_bind_uniform_set(list, accum_set, 0);
		rd->compute_list_dispatch_threads(list, width, height, 1);
		rd->compute_list_end();
	}
	if (profile) {
		rd->capture_timestamp(String(label) + "end");
	}
	history.environment = data->environment;
	history.previous_view_projection = proj * Projection(camera.affine_inverse());
	history.previous_camera = camera;
	history.frame = frame;
}
