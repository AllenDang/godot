// Exact std140 UBO matching AngeUnifiedParamsUBO (1264 bytes):
struct AngeUnifiedParams {
	mat4 prev_view_proj;
	vec4 prev_view_depth_row;
	vec4 prev_camera_origin_ortho;

	vec4 capsule_p0_radius[16];
	vec4 capsule_p1_strength[16];
	uvec4 capsule_and_zbin_counts;

	vec4 zbin_depth_params;

	vec4 gi_cascade_origin_inv_step[3];
	vec4 gi_cascade_scroll_offset[3]; // [2].yz = water height grid rows, caustic map side.
	vec4 gi_params0;
	vec4 gi_sky_ambient_top;
	vec4 gi_sky_ambient_ground;
	vec3 flat_reflection;
	float sdsm_active;
	vec4 dir_soft_cone_radius[2];
	vec4 primary_sun_prev_clip_dir;
	vec4 waterline;
	vec4 water_extinction;
	vec4 water_scatter;
	vec4 water_ray_controls;
	vec4 water_budget;
	vec4 water_height_grid_bounds; // Origin XZ, inverse span, width (zero disables).
	vec4 water_caustic_params;
	vec4 water_reflection_params;
	vec4 water_tier_flags;
	vec4 water_near_profile[8];
	vec4 water_profile_control; // yz: amplitude/wavelength before projection, distance bounds after.
	vec4 shadow_dimensions; // Atlas size, last minmax tile.
	mat4 view_to_prev_clip;
	vec4 prev_depth_scale;
	vec4 fog_terrain_rect;
	vec4 fog_terrain_heights;
};
