/**************************************************************************/
/*  render_scene_data_rd.cpp                                              */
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

#include "render_scene_data_rd.h"

#include "servers/rendering/renderer_rd/ange_unified/near_volumetric_fog.h"
#include "servers/rendering/renderer_rd/environment/aerial_perspective.h"
#include "servers/rendering/renderer_rd/environment/hemioct_cloud_cache.h"
#include "servers/rendering/renderer_rd/renderer_scene_render_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server_globals.h"

Transform3D RenderSceneDataRD::get_cam_transform() const {
	return cam_transform;
}

Projection RenderSceneDataRD::get_cam_projection() const {
	Projection correction;
	correction.set_depth_correction(flip_y);
	correction.add_jitter_offset(taa_jitter);

	return correction * cam_projection;
}

uint32_t RenderSceneDataRD::get_view_count() const {
	return view_count;
}

Vector3 RenderSceneDataRD::get_view_eye_offset(uint32_t p_view) const {
	ERR_FAIL_UNSIGNED_INDEX_V(p_view, view_count, Vector3());

	return view_eye_offset[p_view];
}

Projection RenderSceneDataRD::get_view_projection(uint32_t p_view) const {
	ERR_FAIL_UNSIGNED_INDEX_V(p_view, view_count, Projection());

	Projection correction;
	correction.set_depth_correction(flip_y);
	correction.add_jitter_offset(taa_jitter);

	return correction * view_projection[p_view];
}

RID RenderSceneDataRD::cloud_plate_resources(RID p_env, float *r_control, float *r_origin) {
	const auto plate = RendererEnvironmentStorage::get_singleton()->environment_get_cloud_plate(p_env);
	auto *storage = RendererRD::TextureStorage::get_singleton();
	if (plate.mode == 2) {
		RID map = HemioctCloudCache::shadow(p_env, r_control, r_origin);
		if (map.is_valid()) {
			return map;
		}
	}
	const bool active = plate.mode == 1 && plate.texture.is_valid() && plate.shape.w > 0 && plate.shape.z > 0;
	if (r_control) {
		r_control[0] = active ? 1.0f : 0.0f;
		r_control[1] = plate.shape.x;
		r_control[2] = plate.shape.w * plate.shape.z;
		r_control[3] = plate.wind.w;
		r_origin[0] = plate.wind.x;
		r_origin[1] = plate.wind.y;
		r_origin[2] = plate.wind.z;
		r_origin[3] = plate.shape.y;
	}
	return active ? storage->texture_get_rd_texture(plate.texture, true) : storage->texture_rd_get_default(RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_WHITE);
}

RID RenderSceneDataRD::create_uniform_buffer() {
	return RD::get_singleton()->uniform_buffer_create(sizeof(UBODATA));
}

void RenderSceneDataRD::update_ubo(RID p_uniform_buffer, RSE::ViewportDebugDraw p_debug_mode, RID p_env, RID p_reflection_probe_instance, RID p_camera_attributes, bool p_pancake_shadows, const Size2i &p_screen_size, const Size2 &p_viewport_size, const Color &p_default_bg_color, float p_luminance_multiplier, bool p_opaque_render_buffers, bool p_apply_alpha_multiplier, RenderSceneBuffersRD *p_flora_view, RID p_radiance, Error *p_error, LocalVector<uint8_t> *r_ubo_cache) {
	RendererSceneRenderRD *render_scene_render = RendererSceneRenderRD::get_singleton();

	UBODATA ubo_data{};

	// just for easy access..
	UBO &ubo = ubo_data.ubo;
	UBO &prev_ubo = ubo_data.prev_ubo;

	Projection correction;
	correction.set_depth_correction(flip_y);
	correction.add_jitter_offset(taa_jitter);
	Projection projection = correction * cam_projection;

	//store camera into ubo
	RendererRD::MaterialStorage::store_camera(projection, ubo.projection_matrix);
	RendererRD::MaterialStorage::store_camera(projection.inverse(), ubo.inv_projection_matrix);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(cam_transform, ubo.inv_view_matrix);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(cam_transform.affine_inverse(), ubo.view_matrix);

#ifdef REAL_T_IS_DOUBLE
	RendererRD::MaterialStorage::split_double(-cam_transform.origin.x, &ubo.inv_view_matrix[3], &ubo.inv_view_precision[0]);
	RendererRD::MaterialStorage::split_double(-cam_transform.origin.y, &ubo.inv_view_matrix[7], &ubo.inv_view_precision[1]);
	RendererRD::MaterialStorage::split_double(-cam_transform.origin.z, &ubo.inv_view_matrix[11], &ubo.inv_view_precision[2]);
#endif

	for (uint32_t v = 0; v < view_count; v++) {
		projection = correction * view_projection[v];
		RendererRD::MaterialStorage::store_camera(projection, ubo.projection_matrix_view[v]);
		RendererRD::MaterialStorage::store_camera(projection.inverse(), ubo.inv_projection_matrix_view[v]);

		ubo.eye_offset[v][0] = view_eye_offset[v].x;
		ubo.eye_offset[v][1] = view_eye_offset[v].y;
		ubo.eye_offset[v][2] = view_eye_offset[v].z;
		ubo.eye_offset[v][3] = 0.0;
	}

	RendererRD::MaterialStorage::store_transform(main_cam_transform, ubo.main_cam_inv_view_matrix);

	ubo.taa_jitter[0] = taa_jitter.x;
	ubo.taa_jitter[1] = taa_jitter.y;
	ubo.taa_frame_count = taa_frame_count;

	ubo.z_far = z_far;
	ubo.z_near = z_near;

	ubo.flags = p_reflection_probe_instance.is_valid() ? SCENE_DATA_FLAGS_IN_REFLECTION_PROBE : 0;
	ubo.flags |= dual_source_fog ? SCENE_DATA_FLAGS_DUAL_SOURCE_FOG : 0;
	if (!p_reflection_probe_instance.is_valid() && p_env.is_valid() &&
			bool(RendererEnvironmentStorage::get_singleton()->environment_get_postfx_state(p_env).get("working_acescg", false))) {
		ubo.flags |= SCENE_DATA_FLAGS_WORKING_ACESCG;
	}

	ubo.flags |= p_pancake_shadows ? SCENE_DATA_FLAGS_USE_PANCAKE_SHADOWS : 0;

	if (!shadow_pass) {
		RendererRD::MaterialStorage::store_soft_shadow_kernel(render_scene_render->directional_penumbra_shadow_kernel_get(), ubo.directional_penumbra_shadow_kernel);
		RendererRD::MaterialStorage::store_soft_shadow_kernel(render_scene_render->directional_soft_shadow_kernel_get(), ubo.directional_soft_shadow_kernel);
		RendererRD::MaterialStorage::store_soft_shadow_kernel(render_scene_render->penumbra_shadow_kernel_get(), ubo.penumbra_shadow_kernel);
		RendererRD::MaterialStorage::store_soft_shadow_kernel(render_scene_render->soft_shadow_kernel_get(), ubo.soft_shadow_kernel);
	}
	ubo.camera_visible_layers = camera_visible_layers;
	ubo.pass_alpha_multiplier = p_opaque_render_buffers && p_apply_alpha_multiplier ? 0.0f : 1.0f;

	ubo.viewport_size[0] = p_viewport_size.x;
	ubo.viewport_size[1] = p_viewport_size.y;

	Size2 screen_pixel_size = Vector2(1.0, 1.0) / Size2(p_screen_size);
	ubo.screen_pixel_size[0] = screen_pixel_size.x;
	ubo.screen_pixel_size[1] = screen_pixel_size.y;

	ubo.shadow_atlas_pixel_size[0] = shadow_atlas_pixel_size.x;
	ubo.shadow_atlas_pixel_size[1] = shadow_atlas_pixel_size.y;

	ubo.directional_shadow_pixel_size[0] = directional_shadow_pixel_size.x;
	ubo.directional_shadow_pixel_size[1] = directional_shadow_pixel_size.y;

	ubo.radiance_pixel_size = radiance_pixel_size;
	ubo.radiance_border_size = radiance_border_size;

	ubo.reflection_atlas_border_size[0] = reflection_atlas_border_size.x;
	ubo.reflection_atlas_border_size[1] = reflection_atlas_border_size.y;

	ubo.time = time;

	ubo.directional_light_count = directional_light_count;
	ubo.dual_paraboloid_side = dual_paraboloid_side;
	ubo.opaque_prepass_threshold = opaque_prepass_threshold;
	ubo.flags |= material_uv2_mode ? SCENE_DATA_FLAGS_USE_UV2_MATERIAL : 0;
	ubo.flags |= shadow_pass ? SCENE_DATA_FLAGS_IN_SHADOW_PASS : 0;

	if (p_debug_mode == RSE::VIEWPORT_DEBUG_DRAW_UNSHADED) {
		ubo.flags |= SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT;
		ubo.ambient_light_color_energy[0] = 1;
		ubo.ambient_light_color_energy[1] = 1;
		ubo.ambient_light_color_energy[2] = 1;
		ubo.ambient_light_color_energy[3] = 1.0;
	} else if (p_env.is_valid()) {
		RSE::EnvironmentBG env_bg = render_scene_render->environment_get_background(p_env);
		RSE::EnvironmentAmbientSource ambient_src = render_scene_render->environment_get_ambient_source(p_env);

		float bg_energy_multiplier = render_scene_render->environment_get_bg_energy_multiplier(p_env);

		ubo.ambient_light_color_energy[3] = bg_energy_multiplier;

		ubo.ambient_color_sky_mix = render_scene_render->environment_get_ambient_sky_contribution(p_env);

		//ambient
		if (ambient_src == RSE::ENV_AMBIENT_SOURCE_BG && (env_bg == RSE::ENV_BG_CLEAR_COLOR || env_bg == RSE::ENV_BG_COLOR)) {
			Color color = env_bg == RSE::ENV_BG_CLEAR_COLOR ? p_default_bg_color : render_scene_render->environment_get_bg_color(p_env);
			color = color.srgb_to_linear();

			ubo.ambient_light_color_energy[0] = color.r * bg_energy_multiplier;
			ubo.ambient_light_color_energy[1] = color.g * bg_energy_multiplier;
			ubo.ambient_light_color_energy[2] = color.b * bg_energy_multiplier;
			ubo.flags |= SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT;
		} else {
			float energy = render_scene_render->environment_get_ambient_light_energy(p_env);
			Color color = render_scene_render->environment_get_ambient_light(p_env);
			color = color.srgb_to_linear();
			ubo.ambient_light_color_energy[0] = color.r * energy;
			ubo.ambient_light_color_energy[1] = color.g * energy;
			ubo.ambient_light_color_energy[2] = color.b * energy;

			bool use_ambient_cubemap = (ambient_src == RSE::ENV_AMBIENT_SOURCE_BG && env_bg == RSE::ENV_BG_SKY) || ambient_src == RSE::ENV_AMBIENT_SOURCE_SKY;
			bool use_ambient_light = use_ambient_cubemap || ambient_src == RSE::ENV_AMBIENT_SOURCE_COLOR;
			ubo.flags |= use_ambient_cubemap ? SCENE_DATA_FLAGS_USE_AMBIENT_CUBEMAP : 0;
			ubo.flags |= use_ambient_light ? SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT : 0;
		}

		//specular
		RSE::EnvironmentReflectionSource ref_src = render_scene_render->environment_get_reflection_source(p_env);
		if ((ref_src == RSE::ENV_REFLECTION_SOURCE_BG && env_bg == RSE::ENV_BG_SKY) || ref_src == RSE::ENV_REFLECTION_SOURCE_SKY) {
			ubo.flags |= SCENE_DATA_FLAGS_USE_REFLECTION_CUBEMAP;
		} else if (ref_src == RSE::ENV_REFLECTION_SOURCE_BG && (env_bg == RSE::ENV_BG_COLOR || env_bg == RSE::ENV_BG_CLEAR_COLOR)) {
			const Color background = env_bg == RSE::ENV_BG_COLOR ? render_scene_render->environment_get_bg_color(p_env) : p_default_bg_color;
			const float exposure = p_camera_attributes.is_valid() ? RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_camera_attributes) : 1.0f;
			const Color radiance = background.srgb_to_linear() * (bg_energy_multiplier * render_scene_render->environment_get_bg_intensity(p_env) * exposure);
			ubo.flat_reflection[0] = radiance.r;
			ubo.flat_reflection[1] = radiance.g;
			ubo.flat_reflection[2] = radiance.b;
		}

		if ((ubo.flags & SCENE_DATA_FLAGS_USE_AMBIENT_CUBEMAP) || (ubo.flags & SCENE_DATA_FLAGS_USE_REFLECTION_CUBEMAP) || RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_env).source[3] > 0.0f) {
			Basis sky_transform = render_scene_render->environment_get_sky_orientation(p_env);
			sky_transform = sky_transform.inverse() * cam_transform.basis;
			RendererRD::MaterialStorage::store_transform_3x3(sky_transform, ubo.radiance_inverse_xform);
		}

		ubo.flags |= render_scene_render->environment_get_fog_enabled(p_env) ? SCENE_DATA_FLAGS_USE_FOG : 0;
		cloud_plate_resources(p_env, ubo.air.cloud_shadow_params, ubo.air.cloud_shadow_origin_and_rect);
		if (ubo.air.cloud_shadow_params[0] != 2.0f) {
			for (int axis = 0; axis < 3; ++axis) {
				ubo.air.cloud_shadow_origin_and_rect[axis] += cam_transform.origin[axis];
			}
		}
		ubo.air.froxel_params[0] = NearVolumetricFog::mode(p_flora_view);
		const bool dense_fog = NearVolumetricFog::ultra(p_flora_view);
		ubo.air.froxel_params[1] = dense_fog ? NearVolumetricFog::ULTRA_DISTANCE : NearVolumetricFog::MAX_DISTANCE;
		ubo.air.froxel_params[2] = 1.0f / Math::log2(2.0f * ubo.air.froxel_params[1]);
		ubo.air.froxel_params[3] = dense_fog ? NearVolumetricFog::ULTRA_DEPTH : NearVolumetricFog::DEPTH;
		ubo.height_fog = RendererEnvironmentStorage::get_singleton()->environment_get_height_fog_data(p_env);
		auto *ap = RendererRD::AerialPerspective::get_singleton();
		const Vector4 spectral = ap ? ap->get_extinction_and_start(p_env) : Vector4(1, 1, 1, 32);
		for (int i = 0; i < 4; ++i) {
			ubo.air.ap_extinction_ratio_and_start[i] = spectral[i];
		}
		ubo.air.hfog_phase_and_mip[0] = ubo.height_fog.options[3];
		ubo.air.hfog_phase_and_mip[1] = -0.25f;
		ubo.air.hfog_phase_and_mip[2] = MAX(ubo.height_fog.options[0], 0.75f);
		ubo.air.hfog_phase_and_mip[3] = ubo.height_fog.density[3] + 600.0f;
		for (int i = 0; i < 4; i++) {
			ubo.aerial_perspective[i] = aerial_perspective_parameters[i];
		}
		ubo.height_fog_view[1] = p_reflection_probe_instance.is_valid() ? 1.0f : 0.0f;

		ubo.fog_density = render_scene_render->environment_get_fog_density(p_env);
		ubo.fog_height = render_scene_render->environment_get_fog_height(p_env);
		ubo.fog_height_density = render_scene_render->environment_get_fog_height_density(p_env);
		ubo.fog_aerial_perspective = render_scene_render->environment_get_fog_aerial_perspective(p_env);

		ubo.fog_depth_curve = render_scene_render->environment_get_fog_depth_curve(p_env);
		ubo.fog_depth_end = render_scene_render->environment_get_fog_depth_end(p_env) > 0.0 ? render_scene_render->environment_get_fog_depth_end(p_env) : ubo.z_far;
		ubo.fog_depth_begin = MIN(render_scene_render->environment_get_fog_depth_begin(p_env), ubo.fog_depth_end - 0.001);

		Color fog_color = render_scene_render->environment_get_fog_light_color(p_env).srgb_to_linear();
		float fog_energy = render_scene_render->environment_get_fog_light_energy(p_env);

		ubo.fog_light_color[0] = fog_color.r * fog_energy;
		ubo.fog_light_color[1] = fog_color.g * fog_energy;
		ubo.fog_light_color[2] = fog_color.b * fog_energy;

		ubo.fog_sun_scatter = render_scene_render->environment_get_fog_sun_scatter(p_env);
	} else {
		if (!(p_reflection_probe_instance.is_valid() && RendererRD::LightStorage::get_singleton()->reflection_probe_is_interior(p_reflection_probe_instance))) {
			ubo.flags |= SCENE_DATA_FLAGS_USE_AMBIENT_LIGHT;
			Color clear_color = p_default_bg_color;
			clear_color = clear_color.srgb_to_linear();
			ubo.ambient_light_color_energy[0] = clear_color.r;
			ubo.ambient_light_color_energy[1] = clear_color.g;
			ubo.ambient_light_color_energy[2] = clear_color.b;
			ubo.ambient_light_color_energy[3] = 1.0;
			if (p_reflection_probe_instance.is_null()) {
				ubo.flat_reflection[0] = clear_color.r;
				ubo.flat_reflection[1] = clear_color.g;
				ubo.flat_reflection[2] = clear_color.b;
			}
		}
	}

	if (!shadow_pass) {
		for (int i = 0; i < 4; i++) {
			ubo.sky_capture_data[i] = 0.0f;
			ubo.sky_capture_fallback[i] = 0.0f;
		}
		Basis old_capture_correction, next_capture_correction;
		if (p_env.is_valid()) {
			render_scene_render->get_sky()->sky_get_capture_orientation_corrections(render_scene_render->environment_get_sky(p_env), render_scene_render->environment_get_sky_orientation(p_env), old_capture_correction, next_capture_correction);
		}
		RendererRD::MaterialStorage::store_transform_3x3(old_capture_correction, ubo.sky_capture_old_xform);
		RendererRD::MaterialStorage::store_transform_3x3(next_capture_correction, ubo.sky_capture_next_xform);
	}
	ubo.height_fog_view[0] = cam_orthogonal ? 1.0f : 0.0f;
	if (p_camera_attributes.is_valid()) {
		ubo.emissive_exposure_normalization = RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_camera_attributes);
		ubo.IBL_exposure_normalization = 1.0;
		if (p_env.is_valid()) {
			RID sky_rid = render_scene_render->environment_get_sky(p_env);
			if (sky_rid.is_valid()) {
				float current_exposure = RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_camera_attributes) * render_scene_render->environment_get_bg_intensity(p_env) / p_luminance_multiplier;
				ubo.IBL_exposure_normalization = current_exposure / MAX(0.001, render_scene_render->get_sky()->sky_get_baked_exposure(sky_rid));
			}
		}
	} else if (emissive_exposure_normalization > 0.0) {
		// This branch is triggered when using render_material().
		// Emissive is set outside the function.
		ubo.emissive_exposure_normalization = emissive_exposure_normalization;
		// IBL isn't used don't set it.
	} else {
		ubo.emissive_exposure_normalization = 1.0;
		ubo.IBL_exposure_normalization = 1.0;
	}

	if (p_env.is_valid()) {
		RID capture_sky = render_scene_render->environment_get_sky(p_env);
		if (render_scene_render->get_sky()->sky_get_capture_sampling(capture_sky, p_reflection_probe_instance.is_valid(), ubo.sky_capture_data, ubo.sky_capture_fallback)) {
			ubo.height_fog_view[2] = ubo.sky_capture_data[2];
			// Managed maps store canonical FP16 radiance including sky artistry.
			// The material shader applies its output storage conversion after lighting.
			// Only camera exposure belongs here, or Mobile would divide radiance twice.
			ubo.IBL_exposure_normalization = p_camera_attributes.is_valid() ? RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_camera_attributes) : 1.0f;
			ubo.ambient_light_color_energy[3] = 1.0f;
		}
	}

	bool roughness_limiter_enabled = p_opaque_render_buffers && render_scene_render->screen_space_roughness_limiter_is_active();
	ubo.flags |= roughness_limiter_enabled ? SCENE_DATA_FLAGS_USE_ROUGHNESS_LIMITER : 0;
	ubo.roughness_limiter_amount = render_scene_render->screen_space_roughness_limiter_get_amount() * roughness_limiter_scale;
	ubo.roughness_limiter_limit = render_scene_render->screen_space_roughness_limiter_get_limit();

	if (calculate_motion_vectors) {
		// Q : Should we make a complete copy or should we define a separate UBO with just the components we need?
		memcpy(&prev_ubo, &ubo, sizeof(UBO));

		Projection prev_correction;
		prev_correction.set_depth_correction(true);
		prev_correction.add_jitter_offset(prev_taa_jitter);
		Projection prev_projection = prev_correction * prev_cam_projection;

		//store camera into ubo
		RendererRD::MaterialStorage::store_camera(prev_projection, prev_ubo.projection_matrix);
		RendererRD::MaterialStorage::store_camera(prev_projection.inverse(), prev_ubo.inv_projection_matrix);
		RendererRD::MaterialStorage::store_transform_transposed_3x4(prev_cam_transform, prev_ubo.inv_view_matrix);
		RendererRD::MaterialStorage::store_transform_transposed_3x4(prev_cam_transform.affine_inverse(), prev_ubo.view_matrix);

#ifdef REAL_T_IS_DOUBLE
		RendererRD::MaterialStorage::split_double(-prev_cam_transform.origin.x, &prev_ubo.inv_view_matrix[3], &prev_ubo.inv_view_precision[0]);
		RendererRD::MaterialStorage::split_double(-prev_cam_transform.origin.y, &prev_ubo.inv_view_matrix[7], &prev_ubo.inv_view_precision[1]);
		RendererRD::MaterialStorage::split_double(-prev_cam_transform.origin.z, &prev_ubo.inv_view_matrix[11], &prev_ubo.inv_view_precision[2]);
#endif

		for (uint32_t v = 0; v < view_count; v++) {
			prev_projection = prev_correction * prev_view_projection[v];
			RendererRD::MaterialStorage::store_camera(prev_projection, prev_ubo.projection_matrix_view[v]);
			RendererRD::MaterialStorage::store_camera(prev_projection.inverse(), prev_ubo.inv_projection_matrix_view[v]);
		}
		prev_ubo.taa_jitter[0] = prev_taa_jitter.x;
		prev_ubo.taa_jitter[1] = prev_taa_jitter.y;
		prev_ubo.time -= time_step > 0.0f ? time_step : prev_time_step;
	}

	if (p_flora_view && p_flora_view->is_flora_tile_vis_active() && p_flora_view->get_flora_air_callback().is_valid()) {
		struct alignas(16) FloraAirView {
			RendererEnvironmentStorage::HeightFogData height_fog;
			UnifiedAirTransportGPU air;
			float view[4], aerial_perspective[4], radiance_inverse_xform[12];
			float capture_data[4], capture_fallback[4], old_xform[12], next_xform[12];
			float depth[4], depth_color[4];
			uint32_t light_grid[4];
			float grid_depth[4], terrain_rect[4], terrain_heights[4], sampling[4];
		};
		static_assert(sizeof(FloraAirView) == 34 * 16);
		FloraAirView f{};
		f.height_fog = ubo.height_fog;
		f.air = ubo.air;
		f.view[0] = ubo.height_fog_view[0];
		f.view[1] = ubo.height_fog_view[2];
		f.view[2] = ubo.z_near;
		f.view[3] = ubo.z_far;
		memcpy(f.aerial_perspective, ubo.aerial_perspective, sizeof(f.aerial_perspective));
		memcpy(f.radiance_inverse_xform, ubo.radiance_inverse_xform, sizeof(f.radiance_inverse_xform));
		memcpy(f.capture_data, ubo.sky_capture_data, sizeof(f.capture_data));
		memcpy(f.capture_fallback, ubo.sky_capture_fallback, sizeof(f.capture_fallback));
		memcpy(f.old_xform, ubo.sky_capture_old_xform, sizeof(f.old_xform));
		memcpy(f.next_xform, ubo.sky_capture_next_xform, sizeof(f.next_xform));
		f.depth[0] = ubo.fog_depth_curve;
		f.depth[1] = ubo.fog_depth_begin;
		f.depth[2] = ubo.fog_depth_end;
		f.depth[3] = ubo.fog_density;
		memcpy(f.depth_color, ubo.fog_light_color, sizeof(ubo.fog_light_color));
		f.depth_color[3] = ubo.fog_aerial_perspective;
		f.sampling[0] = ubo.radiance_border_size;
		f.sampling[1] = render_scene_render->get_roughness_layers() - 1;
		f.sampling[2] = ubo.emissive_exposure_normalization;
		f.sampling[3] = (ubo.flags & SCENE_DATA_FLAGS_USE_FOG) && render_scene_render->environment_get_fog_mode(p_env) == RSE::ENV_FOG_MODE_DEPTH;
		PackedByteArray params;
		params.resize(sizeof(f));
		memcpy(params.ptrw(), &f, sizeof(f));
		if (p_radiance.is_null()) {
			p_radiance = RendererRD::TextureStorage::get_singleton()->texture_rd_get_default(render_scene_render->is_using_radiance_octmap_array() ? RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_2D_ARRAY_BLACK : RendererRD::TextureStorage::DEFAULT_RD_TEXTURE_BLACK);
		}
		RID next = p_env.is_valid() ? render_scene_render->get_sky()->sky_get_next_radiance_texture_rd(render_scene_render->environment_get_sky(p_env), false) : RID();
		bool active = (f.height_fog.control[3] > 0 && f.height_fog.control[0] > 0) || f.sampling[3] > 0 || f.aerial_perspective[0] > 0;
		p_flora_view->get_flora_air_callback().call(params, p_radiance, next.is_valid() ? next : p_radiance, RendererRD::AerialPerspective::get_singleton()->get_texture(0), cloud_plate_resources(p_env), active || f.air.froxel_params[0] > 0, RID(), RID(), RID(), Array(), NearVolumetricFog::texture(p_flora_view, false), NearVolumetricFog::texture(p_flora_view, true));
	}

	const uint32_t upload_size = calculate_motion_vectors ? sizeof(UBODATA) : sizeof(UBO);
	if (r_ubo_cache) {
		r_ubo_cache->resize(upload_size);
		memcpy(r_ubo_cache->ptr(), &ubo_data, upload_size);
	}

	uniform_buffer = p_uniform_buffer;
	const Error error = RD::get_singleton()->buffer_update(uniform_buffer, 0, upload_size, &ubo_data);
	if (p_error && *p_error == OK) {
		*p_error = error;
	}
}

Error RenderSceneDataRD::upload_resized_ubo_from_cache(RID p_target_uniform_buffer, const LocalVector<uint8_t> &p_ubo_cache, const Size2i &p_screen_size, const Size2 &p_viewport_size) {
	ERR_FAIL_COND_V(p_target_uniform_buffer.is_null(), ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(p_ubo_cache.size() != sizeof(UBO) && p_ubo_cache.size() != sizeof(UBODATA), ERR_INVALID_DATA);
	ERR_FAIL_COND_V(p_screen_size.x <= 0 || p_screen_size.y <= 0, ERR_INVALID_PARAMETER);

	UBODATA patched{};
	memcpy(&patched, p_ubo_cache.ptr(), p_ubo_cache.size());

	const Size2 screen_pixel_size = Vector2(1.0, 1.0) / Size2(p_screen_size);
	patched.ubo.viewport_size[0] = p_viewport_size.x;
	patched.ubo.viewport_size[1] = p_viewport_size.y;
	patched.ubo.screen_pixel_size[0] = screen_pixel_size.x;
	patched.ubo.screen_pixel_size[1] = screen_pixel_size.y;

	if (p_ubo_cache.size() == sizeof(UBODATA)) {
		patched.prev_ubo.viewport_size[0] = p_viewport_size.x;
		patched.prev_ubo.viewport_size[1] = p_viewport_size.y;
		patched.prev_ubo.screen_pixel_size[0] = screen_pixel_size.x;
		patched.prev_ubo.screen_pixel_size[1] = screen_pixel_size.y;
	}

	return RD::get_singleton()->buffer_update(p_target_uniform_buffer, 0, p_ubo_cache.size(), &patched);
}

RID RenderSceneDataRD::get_uniform_buffer() const {
	return uniform_buffer;
}

Error RenderSceneDataRD::build_native_material_fixed_scene_data(Vector<uint8_t> &r_bytes, uint32_t p_width, uint32_t p_height) {
#ifdef REAL_T_IS_DOUBLE
	return ERR_UNAVAILABLE; // Instance192 original shader explicitly refuses this path.
#else
	if (!p_width || !p_height) {
		return ERR_INVALID_PARAMETER;
	}
	UBODATA data{};
	Projection camera;
	camera.set_orthogonal(-1.0, 1.0, -1.0, 1.0, 1.0, 3.0);
	Projection correction;
	correction.set_depth_correction(false);
	const Projection projection = correction * camera;
	const Transform3D identity;
	auto &ubo = data.ubo;
	RendererRD::MaterialStorage::store_camera(projection, ubo.projection_matrix);
	RendererRD::MaterialStorage::store_camera(projection.inverse(), ubo.inv_projection_matrix);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(identity, ubo.inv_view_matrix);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(identity, ubo.view_matrix);
	RendererRD::MaterialStorage::store_camera(projection, ubo.projection_matrix_view[0]);
	RendererRD::MaterialStorage::store_camera(projection.inverse(), ubo.inv_projection_matrix_view[0]);
	RendererRD::MaterialStorage::store_transform(identity, ubo.main_cam_inv_view_matrix);
	RendererRD::MaterialStorage::store_transform_transposed_3x4(identity, ubo.radiance_inverse_xform);
	ubo.viewport_size[0] = float(p_width);
	ubo.viewport_size[1] = float(p_height);
	ubo.screen_pixel_size[0] = 1.0f / float(p_width);
	ubo.screen_pixel_size[1] = 1.0f / float(p_height);
	ubo.z_near = 1.0f;
	ubo.z_far = 3.0f;
	ubo.camera_visible_layers = 1;
	ubo.pass_alpha_multiplier = 1.0f;
	ubo.emissive_exposure_normalization = 1.0f;
	ubo.IBL_exposure_normalization = 1.0f;
	ubo.height_fog_view[0] = 1.0f; // Original orthographic flag, no fog enabled.
	data.prev_ubo = ubo; // Reset, no historical scene input.
	Vector<uint8_t> bytes;
	if (bytes.resize(sizeof(data)) != OK) {
		return ERR_OUT_OF_MEMORY;
	}
	memcpy(bytes.ptrw(), &data, sizeof(data));
	r_bytes = bytes;
	return OK;
#endif
}
