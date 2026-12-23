/**************************************************************************/
/*  near_volumetric_fog.cpp                                               */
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

#include "near_volumetric_fog.h"

#include "core/math/plane.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/renderer_rd/ange_unified/world_volumetric_shafts.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/near_volumetric_accum.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/ange_unified/near_volumetric_inject.glsl.gen.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include "servers/rendering/rendering_server_globals.h"
#include "servers/rendering/storage/environment_storage.h"

namespace {
using Textures = RendererRD::TextureStorage;
// Low two bits select the light layout. The shaft has its own shader group.
enum InjectMode {
	LIGHT_NONE = 0,
	LIGHT_OMNI = 1,
	LIGHT_MIXED = 2,
	LIGHT_FULL = 3,
	LIGHT_LAYOUT_MASK = 3,
	NO_GI = 4,
	NO_SECONDARY_FOG = 8,
	C0_ONLY = 16,
	NO_CLOUD = 32,
	CLOUD_MODE_2 = 64,
	QUARTER_SHAFT = 96,
};

struct ViewParams {
	float inv_projection[16], camera[16], previous_vp[16], previous_view[16];
	RendererEnvironmentStorage::HeightFogData fog;
	float cascade[3][4], cloud[4], cloud_origin[4], frame_params[4], screen[4], settings[4], volume[4];
	uint32_t grid[4];
	float zbin[4], terrain_rect[4], terrain_heights[4];
	uint32_t light_mask[4];
	float precomp[4], sun_wind[4], froxel_size[4];
};
static_assert(RendererSceneRenderImplementation::ANGE_ZBIN_MAX_LIGHTS == 128);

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
	RID inject_version, accum_version, params, linear, repeat, nearest, shadow_linear, shadow_nearest;
	RID pipelines[QUARTER_SHAFT + 1], dense_pipelines[QUARTER_SHAFT], accum_pipeline;
	Programs() {
		RD *rd = RD::get_singleton();
		const String fp16 = rd->has_feature(RD::SUPPORTS_HALF_FLOAT) ? "#define EXPLICIT_FP16\n" : "";
		Vector<ShaderRD::VariantDefine> modes;
		for (int i = 0; i < QUARTER_SHAFT; ++i) {
			String mode = fp16;
			switch (i & LIGHT_LAYOUT_MASK) {
				case LIGHT_NONE:
					mode += "#define NO_LOCAL_LIGHTS\n";
					break;
				case LIGHT_OMNI:
					mode += "#define FROXEL_NO_OVERFLOW\n#define FROXEL_OMNI_ONLY\n";
					break;
				case LIGHT_MIXED:
					mode += "#define FROXEL_NO_OVERFLOW\n";
					break;
			}
			if (i & NO_GI) {
				mode += "#define FROXEL_NO_GI\n";
			}
			if (i & NO_SECONDARY_FOG) {
				mode += "#define FROXEL_NO_SECONDARY_FOG\n";
			}
			if (i & C0_ONLY) {
				mode += "#define FROXEL_C0_ONLY\n";
			}
			if (i & NO_CLOUD) {
				mode += "#define LFV_NO_CLOUD\n";
			} else {
				mode += (i & CLOUD_MODE_2) ? "#define LFV_CLOUD_MODE_2\n" : "#define LFV_CLOUD_MODE_1\n";
			}
			modes.push_back(ShaderRD::VariantDefine(i, mode, false));
		}
		modes.push_back(ShaderRD::VariantDefine(QUARTER_SHAFT, fp16 + "#define QUARTER_SHAFT\n", false));
		inject.initialize(modes);
		accum.initialize(Vector<String>({ fp16 }));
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
	RID get_pipeline(int variant, bool dense) {
		RID &pipe = (variant != QUARTER_SHAFT && dense) ? dense_pipelines[variant] : pipelines[variant];
		if (pipe.is_null()) {
			// Enable the first group before creating the dirty version.
			inject.enable_group(variant);
			if (inject_version.is_null()) {
				inject_version = inject.version_create();
			}
			const RID shader = inject.version_get_shader(inject_version, variant);
			if (variant == QUARTER_SHAFT) {
				pipe = RD::get_singleton()->compute_pipeline_create(shader);
			} else {
				RD::PipelineSpecializationConstant spec;
				spec.type = RD::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL;
				spec.constant_id = 0; // FROXEL_DENSE
				spec.bool_value = dense;
				pipe = RD::get_singleton()->compute_pipeline_create(shader, { spec });
			}
		}
		return pipe;
	}
	~Programs() {
		if (noise.is_valid()) {
			RD::get_singleton()->free_rid(noise);
		}
		if (inject_version.is_valid()) {
			inject.version_free(inject_version);
		}
		if (accum_version.is_valid()) {
			accum.version_free(accum_version);
		}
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
	const RID plate = RenderSceneDataRD::cloud_plate_resources(data->environment, u.cloud, u.cloud_origin);
	const Vector4 wind = storage->environment_get_weather(data->environment).wind;
	if (wind.w > 0) {
		const Vector2 drift = HemioctCloudCache::wind_offset(data->environment, wind, time);
		u.sun_wind[0] = drift.x;
		u.sun_wind[1] = drift.y;
	} else {
		u.sun_wind[0] = float(clouds.wind.x) * float(time);
		u.sun_wind[1] = float(clouds.wind.y) * float(time);
	}
	// Only drop zero terms in the first two columns. Keep both projection offsets.
	const float *ip = u.inv_projection;
	u.frame_params[0] = ip[0];
	u.frame_params[1] = ip[5];
	u.frame_params[2] = !data->scene_data->cam_orthogonal && ip[1] == 0 && ip[2] == 0 && ip[3] == 0 &&
			ip[4] == 0 && ip[6] == 0 && ip[7] == 0;
	u.frame_params[3] = float(frame % 4096);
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
	int mode_bits = 0;
	if (active == 2) {
		u.froxel_size[0] = float(width);
		u.froxel_size[1] = float(height);
		u.froxel_size[2] = 1.0f / float(width);
		u.froxel_size[3] = 1.0f / float(height);
		u.precomp[0] = Math::log2(2.0f * u.volume[0]);
		u.precomp[1] = 1.0f / u.precomp[0];
		u.precomp[2] = u.precomp[0] / float(depth);
		u.precomp[3] = std::exp2(u.precomp[2]);
		if (u.settings[3] <= 0.0f) {
			mode_bits |= NO_GI;
		}
		if (u.fog.secondary[0] <= 0.0f) {
			mode_bits |= NO_SECONDARY_FOG;
		}
		if (data->directional_light_count && u.volume[0] * (1.0f + CMP_EPSILON) < lights->get_first_directional_split()) {
			mode_bits |= C0_ONLY;
		}
		if (!data->directional_light_count || u.cloud[0] < 0.5f || u.cloud[2] <= 0.0f) {
			mode_bits |= NO_CLOUD;
		} else if (u.cloud[0] == 2.0f) {
			mode_bits |= CLOUD_MODE_2;
			const RD::TextureFormat format = rd->texture_get_format(plate);
			u.sun_wind[2] = 1.0f / float(format.width);
			u.sun_wind[3] = 1.0f / float(format.height);
		}
		if (p.accum_pipeline.is_null()) {
			p.accum_version = p.accum.version_create();
			p.accum_pipeline = rd->compute_pipeline_create(p.accum.version_get_shader(p.accum_version, 0));
		}
	}
	const int wg_cnt_x = (width + 7) / 8;
	const int wg_cnt_y = (height + 3) / 4;
	const int wg_cnt_z = (depth + 3) / 4;
	uint32_t last_active_packed = 0u;
	bool has_vol_spot = false;
	bool culled_ortho_spot = false;
	uint32_t grid_omnis = 0u, grid_spots = 0u;
	int lit_min_x = wg_cnt_x, lit_min_y = wg_cnt_y, lit_min_z = wg_cnt_z;
	int lit_max_x = -1, lit_max_y = -1, lit_max_z = -1;
	if (active == 2 && u.grid[3] > 0u && u.fog.control[3] > 0.0f) {
		const float froxel_far = u.volume[0];
		const float slice_log_step = u.precomp[2];
		const bool ortho = data->scene_data->cam_orthogonal;
		// Use the actual clip planes for shifted, Y-flipped and orthographic views.
		const Plane left = proj.get_projection_plane(Projection::PLANE_LEFT);
		const Plane right = proj.get_projection_plane(Projection::PLANE_RIGHT);
		const Plane bottom = proj.get_projection_plane(Projection::PLANE_BOTTOM);
		const Plane top = proj.get_projection_plane(Projection::PLANE_TOP);
		const auto &entries = input.grid.get_lights();
		for (uint32_t slot = 0; slot < entries.size() && slot < RendererSceneRenderImplementation::ANGE_ZBIN_MAX_LIGHTS; ++slot) {
			const auto &light = entries[slot];
			const uint32_t type = light.packed_type_and_index >> 30u;
			grid_omnis += type == 0u;
			grid_spots += type == 1u;
			if (!light.volumetric || type > 1u) {
				continue;
			}
			const float range = light.radius;
			const Vector3 &vp = light.view_pos;
			const float neg_z = -vp.z;
			if (neg_z + range < 0.0f) {
				continue;
			}
			const float reach = froxel_far + range;
			if (ortho ? neg_z > reach : vp.length_squared() > reach * reach) {
				continue;
			}
			const float r_pad = range * 1.02f;
			if (left.distance_to(vp) > r_pad || right.distance_to(vp) > r_pad ||
					bottom.distance_to(vp) > r_pad || top.distance_to(vp) > r_pad) {
				// Orthographic views previously tested depth alone. A rejected spot
				// can still force the original mixed layout's overflow boundary.
				culled_ortho_spot |= ortho && type == 1u;
				continue;
			}
			u.light_mask[slot >> 5] |= 1u << (slot & 31u);
			last_active_packed = grid_omnis + grid_spots;
			has_vol_spot |= type == 1u;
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
	const bool has_froxel_local_lights = last_active_packed != 0u;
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

	// Slots beyond the original 16 use per-froxel tile tests and FP32 accumulation.
	// Inactive IDs before the last active slot still count, trailing ones cannot overflow.
	const uint32_t packed_count = grid_omnis + ((has_vol_spot || culled_ortho_spot) ? grid_spots : 0u);
	const bool can_overflow = packed_count > 16u && last_active_packed > 16u;
	const int layout = can_overflow ? LIGHT_FULL : (has_vol_spot ? LIGHT_MIXED : LIGHT_OMNI);
	const int lit_variant = mode_bits | layout;
	const int variant = active == 1 ? QUARTER_SHAFT : (has_froxel_local_lights && !split_lit_box ? lit_variant : mode_bits);
	const RID directional = data->directional_light_count ? lights->directional_shadow_get_texture() : RID();
	const RID target = texture(rb.ptr(), active == 1);
	RID history_prev, history_curr;
	auto build_inject_set = [&](int p_var, RID &r_pipeline) -> RID {
		r_pipeline = p.get_pipeline(p_var, dense);
		const RID sh = p.inject.version_get_shader(p.inject_version, p_var);
		LocalVector<RD::Uniform> uniforms;
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p.params));
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 1, lights->get_directional_light_buffer()));
		uniforms.push_back(sampled(2, dense ? p.shadow_linear : p.shadow_nearest, sampled_texture(directional, Textures::DEFAULT_RD_TEXTURE_DEPTH)));
		if (p_var == QUARTER_SHAFT || !(p_var & NO_CLOUD)) {
			uniforms.push_back(sampled(3, p.linear, plate));
		}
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
			uniforms.push_back(sampled(6, p.repeat, HemioctCloudCache::fog_noise_texture()));
			if (!(p_var & NO_GI)) {
				uniforms.push_back(sampled(7, p.linear, input.irradiance));
			}
			const int light_layout = p_var & LIGHT_LAYOUT_MASK;
			if (light_layout != LIGHT_NONE) {
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 8, input.grid.get_buffer()));
				uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 11, lights->get_omni_light_buffer()));
				if (light_layout != LIGHT_OMNI) {
					uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 12, lights->get_spot_light_buffer()));
				}
				uniforms.push_back(sampled(13, dense ? p.shadow_linear : p.shadow_nearest, sampled_texture(atlas_tex, Textures::DEFAULT_RD_TEXTURE_DEPTH)));
			}
			if (dense && !p.noise.is_valid()) {
				p.noise = WorldVolumetricShafts::create_blue_noise();
			}
			uniforms.push_back(sampled(15, p.nearest, sampled_texture(p.noise, Textures::DEFAULT_RD_TEXTURE_BLACK)));
		}
		return cache->get_cache_vec(sh, 0, uniforms);
	};
	RID main_pipeline, lit_pipeline;
	const RID set_main = build_inject_set(variant, main_pipeline);
	const RID set_lit = split_lit_box ? build_inject_set(lit_variant, lit_pipeline) : RID();
	const char *label = dense ? "NearVolumetric/Ultra/" : active == 2 ? "NearVolumetric/High/"
																	  : "NearVolumetric/Balanced/";
	static const bool profile = OS::get_singleton()->get_environment("ANGE_GPU_PASS_PROFILE") == "1";
	if (profile) {
		rd->capture_timestamp(String(label) + "begin");
	}
	auto list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, main_pipeline);
	rd->compute_list_bind_uniform_set(list, set_main, 0);
	if (active == 1) {
		rd->compute_list_dispatch(list, (size.x + 31) / 32, (size.y + 31) / 32, 1);
	} else {
		rd->compute_list_dispatch(list, wg_cnt_x, wg_cnt_y, wg_cnt_z);
		if (split_lit_box) {
			// The unlit dispatch skipped these workgroups, so no barrier is needed.
			rd->compute_list_bind_compute_pipeline(list, lit_pipeline);
			rd->compute_list_bind_uniform_set(list, set_lit, 0);
			rd->compute_list_dispatch(list, uint32_t(lit_max_x - lit_min_x + 1), uint32_t(lit_max_y - lit_min_y + 1), uint32_t(lit_max_z - lit_min_z + 1));
		}
	}
	rd->compute_list_end();
	if (active == 2) {
		if (profile) {
			rd->capture_timestamp("NearVolumetric/High/injected");
		}
		RID accum_set = cache->get_cache(p.accum.version_get_shader(p.accum_version, 0), 0,
				RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 0, p.params),
				RD::Uniform(RD::UNIFORM_TYPE_IMAGE, 1, target), sampled(2, p.nearest, history_curr));
		list = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(list, p.accum_pipeline);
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
