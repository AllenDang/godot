/**************************************************************************/
/*  camera_attributes_storage.cpp                                         */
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

#include "camera_attributes_storage.h"

#include "servers/rendering/storage/utilities.h"

#ifdef DEBUG_ENABLED
#include "core/os/os.h"
#endif

RendererCameraAttributes *RendererCameraAttributes::singleton = nullptr;
uint64_t RendererCameraAttributes::auto_exposure_counter = 2;

RendererCameraAttributes::RendererCameraAttributes() {
	singleton = this;
}

RendererCameraAttributes::~RendererCameraAttributes() {
	singleton = nullptr;
}

RID RendererCameraAttributes::camera_attributes_allocate() {
	return camera_attributes_owner.allocate_rid();
}

void RendererCameraAttributes::camera_attributes_initialize(RID p_rid) {
	camera_attributes_owner.initialize_rid(p_rid, CameraAttributes());
}

void RendererCameraAttributes::camera_attributes_free(RID p_rid) {
	camera_attributes_owner.free(p_rid);
}

void RendererCameraAttributes::camera_attributes_set_dof_blur_quality(RSE::DOFBlurQuality p_quality, bool p_use_jitter) {
	dof_blur_quality = p_quality;
	dof_blur_use_jitter = p_use_jitter;
}

void RendererCameraAttributes::camera_attributes_set_dof_blur_bokeh_shape(RSE::DOFBokehShape p_shape) {
	dof_blur_bokeh_shape = p_shape;
}

void RendererCameraAttributes::camera_attributes_set_dof_diaphragm(RID p_camera_attributes, bool p_dof_physical_mode, float p_focal_length_mm, float p_aperture_fstop, float p_focus_distance_m, int p_aperture_blades, float p_blade_curvature, float p_blade_rotation_rad, float p_cats_eye_vignetting, float p_max_coc_px) {
	CameraAttributes *camera = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL(camera);
	ERR_FAIL_COND(!(p_focal_length_mm >= 12.0f && p_focal_length_mm <= 300.0f));
	ERR_FAIL_COND(!(p_aperture_fstop >= 1.0f && p_aperture_fstop <= 22.0f));
	ERR_FAIL_COND(!(p_focus_distance_m >= 0.1f && p_focus_distance_m <= 1000.0f));
	ERR_FAIL_COND(!(p_aperture_blades >= 5 && p_aperture_blades <= 9));
	ERR_FAIL_COND(!(p_blade_curvature >= 0.0f && p_blade_curvature <= 1.0f));
	ERR_FAIL_COND(!(p_blade_rotation_rad >= 0.0f && p_blade_rotation_rad <= float(Math::TAU)));
	ERR_FAIL_COND(!(p_cats_eye_vignetting >= 0.0f && p_cats_eye_vignetting <= 0.85f));
	ERR_FAIL_COND(!(p_max_coc_px >= 4.0f && p_max_coc_px <= 48.0f));
	camera->diaphragm.dof_physical_mode = p_dof_physical_mode;
	camera->diaphragm.focal_length_mm = p_focal_length_mm;
	camera->diaphragm.aperture_fstop = p_aperture_fstop;
	camera->diaphragm.focus_distance_m = p_focus_distance_m;
	camera->diaphragm.aperture_blades = p_aperture_blades;
	camera->diaphragm.blade_curvature = p_blade_curvature;
	camera->diaphragm.blade_rotation_rad = p_blade_rotation_rad;
	camera->diaphragm.cats_eye_vignetting = p_cats_eye_vignetting;
	camera->diaphragm.max_coc_px = p_max_coc_px;
	if (!camera->diaphragm.autofocus_enabled) {
		camera->diaphragm.effective_focus_distance_m = p_focus_distance_m;
		camera->diaphragm.autofocus_target_distance_m = p_focus_distance_m;
	}
}

Dictionary RendererCameraAttributes::camera_attributes_get_dof_diaphragm(RID p_camera_attributes) const {
	const CameraAttributes *camera = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(camera, Dictionary());
	Dictionary result;
	result["dof_physical_mode"] = camera->diaphragm.dof_physical_mode;
	result["focal_length_mm"] = camera->diaphragm.focal_length_mm;
	result["aperture_fstop"] = camera->diaphragm.aperture_fstop;
	result["focus_distance_m"] = camera->diaphragm.focus_distance_m;
	result["aperture_blades"] = camera->diaphragm.aperture_blades;
	result["blade_curvature"] = camera->diaphragm.blade_curvature;
	result["blade_rotation_rad"] = camera->diaphragm.blade_rotation_rad;
	result["cats_eye_vignetting"] = camera->diaphragm.cats_eye_vignetting;
	result["max_coc_px"] = camera->diaphragm.max_coc_px;
	return result;
}

void RendererCameraAttributes::camera_attributes_set_dof_optics(RID p_camera_attributes, const Dictionary &p_optics) {
	CameraAttributes *camera = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL(camera);
	Diaphragm &d = camera->diaphragm;
	const bool prev_af = d.autofocus_enabled;
	if (p_optics.has("autofocus_enabled")) {
		d.autofocus_enabled = bool(p_optics["autofocus_enabled"]);
	}
	if (p_optics.has("autofocus_mode")) {
		d.autofocus_mode = CLAMP(int(p_optics["autofocus_mode"]), 0, 2);
	}
	if (p_optics.has("autofocus_uv_x")) {
		d.autofocus_uv_x = CLAMP(float(p_optics["autofocus_uv_x"]), 0.0f, 1.0f);
	}
	if (p_optics.has("autofocus_uv_y")) {
		d.autofocus_uv_y = CLAMP(float(p_optics["autofocus_uv_y"]), 0.0f, 1.0f);
	}
	if (p_optics.has("autofocus_speed")) {
		d.autofocus_speed = CLAMP(float(p_optics["autofocus_speed"]), 0.1f, 60.0f);
	}
	if (p_optics.has("autofocus_hysteresis_m")) {
		d.autofocus_hysteresis_m = CLAMP(float(p_optics["autofocus_hysteresis_m"]), 0.0f, 5.0f);
	}
	if (p_optics.has("autofocus_min_distance")) {
		d.autofocus_min_distance = CLAMP(float(p_optics["autofocus_min_distance"]), 0.1f, 100.0f);
	}
	if (p_optics.has("autofocus_max_distance")) {
		d.autofocus_max_distance = CLAMP(float(p_optics["autofocus_max_distance"]), d.autofocus_min_distance, 1000.0f);
	}
	if (p_optics.has("focus_breathing")) {
		d.focus_breathing = CLAMP(float(p_optics["focus_breathing"]), 0.0f, 1.0f);
	}
	if (p_optics.has("chromatic_aberration")) {
		d.chromatic_aberration = CLAMP(float(p_optics["chromatic_aberration"]), 0.0f, 1.0f);
	}
	if (p_optics.has("spherical_aberration")) {
		d.spherical_aberration = CLAMP(float(p_optics["spherical_aberration"]), -1.0f, 1.0f);
	}
	if (p_optics.has("temporal")) {
		d.dof_temporal = bool(p_optics["temporal"]);
	}
	if (!d.autofocus_enabled || !prev_af) {
		d.effective_focus_distance_m = d.focus_distance_m;
		d.autofocus_target_distance_m = d.focus_distance_m;
	}
}

Dictionary RendererCameraAttributes::camera_attributes_get_dof_optics(RID p_camera_attributes) const {
	const CameraAttributes *camera = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(camera, Dictionary());
	const Diaphragm &d = camera->diaphragm;
	Dictionary result;
	result["autofocus_enabled"] = d.autofocus_enabled;
	result["autofocus_mode"] = d.autofocus_mode;
	result["autofocus_uv_x"] = d.autofocus_uv_x;
	result["autofocus_uv_y"] = d.autofocus_uv_y;
	result["autofocus_speed"] = d.autofocus_speed;
	result["autofocus_hysteresis_m"] = d.autofocus_hysteresis_m;
	result["autofocus_min_distance"] = d.autofocus_min_distance;
	result["autofocus_max_distance"] = d.autofocus_max_distance;
	result["focus_breathing"] = d.focus_breathing;
	result["chromatic_aberration"] = d.chromatic_aberration;
	result["spherical_aberration"] = d.spherical_aberration;
	result["temporal"] = d.dof_temporal;
	result["effective_focus_distance_m"] = d.effective_focus_distance_m;
	result["autofocus_target_distance_m"] = d.autofocus_target_distance_m;
	return result;
}

void RendererCameraAttributes::camera_attributes_set_dof_blur(RID p_camera_attributes, bool p_far_enable, float p_far_distance, float p_far_transition, bool p_near_enable, float p_near_distance, float p_near_transition, float p_amount) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL(cam_attributes);
#ifdef DEBUG_ENABLED
	if (OS::get_singleton()->get_current_rendering_method() == "gl_compatibility" && (p_far_enable || p_near_enable)) {
		WARN_PRINT_ONCE_ED("Depth of field blur is only available when using the Forward+ or Mobile renderer.");
	}
#endif
	cam_attributes->dof_blur_far_enabled = p_far_enable;
	cam_attributes->dof_blur_far_distance = p_far_distance;
	cam_attributes->dof_blur_far_transition = p_far_transition;

	cam_attributes->dof_blur_near_enabled = p_near_enable;
	cam_attributes->dof_blur_near_distance = p_near_distance;
	cam_attributes->dof_blur_near_transition = p_near_transition;

	cam_attributes->dof_blur_amount = p_amount;
}

bool RendererCameraAttributes::camera_attributes_get_dof_far_enabled(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, false);
	return cam_attributes->dof_blur_far_enabled;
}

float RendererCameraAttributes::camera_attributes_get_dof_far_distance(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->dof_blur_far_distance;
}

float RendererCameraAttributes::camera_attributes_get_dof_far_transition(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->dof_blur_far_transition;
}

bool RendererCameraAttributes::camera_attributes_get_dof_near_enabled(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, false);
	return cam_attributes->dof_blur_near_enabled;
}

float RendererCameraAttributes::camera_attributes_get_dof_near_distance(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->dof_blur_near_distance;
}

float RendererCameraAttributes::camera_attributes_get_dof_near_transition(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->dof_blur_near_transition;
}

float RendererCameraAttributes::camera_attributes_get_dof_blur_amount(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->dof_blur_amount;
}

void RendererCameraAttributes::camera_attributes_set_exposure(RID p_camera_attributes, float p_multiplier, float p_exposure_normalization) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL(cam_attributes);
	if (cam_attributes->exposure_multiplier != p_multiplier || cam_attributes->exposure_normalization != p_exposure_normalization) {
		cam_attributes->exposure_multiplier = p_multiplier;
		cam_attributes->exposure_normalization = p_exposure_normalization;
		// Unshaded voxel capture divides albedo by exposure before quantizing emission.
		RendererUtilities::bump_gi_scene_mutation_epoch();
	}
}

float RendererCameraAttributes::camera_attributes_get_exposure_normalization_factor(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 1.0);

	return cam_attributes->exposure_multiplier * cam_attributes->exposure_normalization;
}

void RendererCameraAttributes::camera_attributes_set_auto_exposure(RID p_camera_attributes, bool p_enable, float p_min_sensitivity, float p_max_sensitivity, float p_speed, float p_scale) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL(cam_attributes);
	if (!cam_attributes->use_auto_exposure && p_enable) {
		cam_attributes->auto_exposure_version = ++auto_exposure_counter;
	}
#ifdef DEBUG_ENABLED
	if ((OS::get_singleton()->get_current_rendering_method() == "gl_compatibility" || OS::get_singleton()->get_current_rendering_method() == "mobile") && p_enable) {
		WARN_PRINT_ONCE_ED("Auto-exposure is only available when using the Forward+ renderer.");
	}
#endif
	cam_attributes->use_auto_exposure = p_enable;
	cam_attributes->auto_exposure_min_sensitivity = p_min_sensitivity;
	cam_attributes->auto_exposure_max_sensitivity = p_max_sensitivity;
	cam_attributes->auto_exposure_adjust_speed = p_speed;
	cam_attributes->auto_exposure_scale = p_scale;
}

float RendererCameraAttributes::camera_attributes_get_auto_exposure_min_sensitivity(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->auto_exposure_min_sensitivity;
}

float RendererCameraAttributes::camera_attributes_get_auto_exposure_max_sensitivity(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->auto_exposure_max_sensitivity;
}

float RendererCameraAttributes::camera_attributes_get_auto_exposure_adjust_speed(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->auto_exposure_adjust_speed;
}

float RendererCameraAttributes::camera_attributes_get_auto_exposure_scale(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0.0);
	return cam_attributes->auto_exposure_scale;
}

uint64_t RendererCameraAttributes::camera_attributes_get_auto_exposure_version(RID p_camera_attributes) {
	CameraAttributes *cam_attributes = camera_attributes_owner.get_or_null(p_camera_attributes);
	ERR_FAIL_NULL_V(cam_attributes, 0);
	return cam_attributes->auto_exposure_version;
}
