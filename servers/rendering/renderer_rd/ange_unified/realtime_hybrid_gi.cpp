/**************************************************************************/
/*  realtime_hybrid_gi.cpp                                                */
/**************************************************************************/

#include "realtime_hybrid_gi.h"

#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"
#include <cstring>

namespace RendererSceneRenderImplementation {

namespace {

struct alignas(16) GiUpdateParamsCPU {
	float rsm_world_to_uv[16];
	float rsm_uv_to_world[16];
	float prev_view_proj[16];
	float prev_inv_view_proj[16];
	float cascade_origin_step[3][4];
	float prev_cascade_origin_inv_step[3][4];
	float sun_dir_and_rsm_valid[4];
	float sun_color_and_hysteresis[4];
	float sky_top_and_prev_valid[4];
	float sky_ground_and_frame[4];
	int32_t slice_update_range[4];
};

struct alignas(16) ScreenGiParamsCPU {
	float proj_mat[16];
	float inv_proj_mat[16];
	int32_t out_size_and_valid[4];
	float radius_and_intensity[4];
};

static void copy_proj(const Projection &p_src, float *r_dst) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			r_dst[i * 4 + j] = p_src.columns[i][j];
		}
	}
}

} // namespace

void RealtimeHybridGI::initialize() {
	if (initialized) {
		return;
	}
	RD *rd = RD::get_singleton();

	// 1. 3D Toroidal World Radiance Clipmap textures (32 x 16 x 96).
	{
		RD::TextureFormat tf_l0;
		tf_l0.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		tf_l0.width = ANGE_GI_DIM_X;
		tf_l0.height = ANGE_GI_DIM_Y;
		tf_l0.depth = ANGE_GI_TOTAL_Z;
		tf_l0.texture_type = RD::TEXTURE_TYPE_3D;
		tf_l0.mipmaps = 1;
		tf_l0.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;

		Vector<uint8_t> zero_l0;
		zero_l0.resize(ANGE_GI_DIM_X * ANGE_GI_DIM_Y * ANGE_GI_TOTAL_Z * 8);
		memset(zero_l0.ptrw(), 0, zero_l0.size());
		Vector<Vector<uint8_t>> init_l0;
		init_l0.push_back(zero_l0);

		irradiance_l0_ping[0] = rd->texture_create(tf_l0, RD::TextureView(), init_l0);
		irradiance_l0_ping[1] = rd->texture_create(tf_l0, RD::TextureView(), init_l0);

		RD::TextureFormat tf_l1 = tf_l0;
		tf_l1.format = RD::DATA_FORMAT_R8G8B8A8_SNORM;
		Vector<uint8_t> zero_l1;
		zero_l1.resize(ANGE_GI_DIM_X * ANGE_GI_DIM_Y * ANGE_GI_TOTAL_Z * 4);
		memset(zero_l1.ptrw(), 0, zero_l1.size());
		Vector<Vector<uint8_t>> init_l1;
		init_l1.push_back(zero_l1);
		direction_l1_tex = rd->texture_create(tf_l1, RD::TextureView(), init_l1);
	}

	// 2. 128x128 Directional RSM targets + Framebuffer.
	{
		RD::TextureFormat tf_c;
		tf_c.format = RD::DATA_FORMAT_R8G8B8A8_UNORM;
		tf_c.width = ANGE_GI_RSM_RES;
		tf_c.height = ANGE_GI_RSM_RES;
		tf_c.mipmaps = 1;
		tf_c.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
		rsm_flux_tex = rd->texture_create(tf_c, RD::TextureView());
		rsm_normal_tex = rd->texture_create(tf_c, RD::TextureView());

		RD::TextureFormat tf_d;
		tf_d.format = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D16_UNORM, RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT)
				? RD::DATA_FORMAT_D16_UNORM
				: RD::DATA_FORMAT_D32_SFLOAT;
		tf_d.width = ANGE_GI_RSM_RES;
		tf_d.height = ANGE_GI_RSM_RES;
		tf_d.mipmaps = 1;
		tf_d.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
		rsm_depth_tex = rd->texture_create(tf_d, RD::TextureView());

		Vector<RID> rsm_att;
		rsm_att.push_back(rsm_flux_tex);
		rsm_att.push_back(rsm_normal_tex);
		rsm_att.push_back(rsm_depth_tex);
		rsm_framebuffer = rd->framebuffer_create(rsm_att);
	}

	// 3. Fallback 1x1 neutral Short-Range GI (RGB=0, AO=1).
	{
		RD::TextureFormat tf;
		tf.format = RD::DATA_FORMAT_R16G16B16A16_SFLOAT;
		tf.width = 2;
		tf.height = 2;
		tf.mipmaps = 1;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT;
		Vector<uint8_t> bytes;
		bytes.resize(2 * 2 * 8);
		uint16_t *h = reinterpret_cast<uint16_t *>(bytes.ptrw());
		const uint16_t one_h = Math::make_half_float(1.0f);
		for (int i = 0; i < 4; i++) {
			h[i * 4 + 0] = 0;
			h[i * 4 + 1] = 0;
			h[i * 4 + 2] = 0;
			h[i * 4 + 3] = one_h;
		}
		Vector<Vector<uint8_t>> init_d;
		init_d.push_back(bytes);
		fallback_white_2d = rd->texture_create(tf, RD::TextureView(), init_d);
	}

	// 4. Compute pipelines & UBOs.
	{
		Vector<String> variants;
		variants.push_back("");
		probe_shader.initialize(variants);
		probe_shader_version = probe_shader.version_create();
		probe_pipeline = rd->compute_pipeline_create(probe_shader.version_get_shader(probe_shader_version, 0));
		probe_params_ubo = rd->uniform_buffer_create(sizeof(GiUpdateParamsCPU));

		screen_shader.initialize(variants);
		screen_shader_version = screen_shader.version_create();
		screen_pipeline = rd->compute_pipeline_create(screen_shader.version_get_shader(screen_shader_version, 0));
		screen_params_ubo = rd->uniform_buffer_create(sizeof(ScreenGiParamsCPU));

		RD::SamplerState ss_lin;
		ss_lin.mag_filter = RD::SAMPLER_FILTER_LINEAR;
		ss_lin.min_filter = RD::SAMPLER_FILTER_LINEAR;
		linear_sampler = rd->sampler_create(ss_lin);

		RD::SamplerState ss_near;
		ss_near.mag_filter = RD::SAMPLER_FILTER_NEAREST;
		ss_near.min_filter = RD::SAMPLER_FILTER_NEAREST;
		nearest_sampler = rd->sampler_create(ss_near);
	}

	initialized = true;
}

void RealtimeHybridGI::free() {
	if (!initialized) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (RID id : { irradiance_l0_ping[0], irradiance_l0_ping[1], direction_l1_tex, rsm_flux_tex, rsm_normal_tex, rsm_depth_tex, fallback_white_2d, probe_pipeline, probe_params_ubo, screen_pipeline, screen_params_ubo, linear_sampler, nearest_sampler }) {
		if (id.is_valid()) {
			rd->free_rid(id);
		}
	}
	if (probe_shader_version.is_valid()) {
		probe_shader.version_free(probe_shader_version);
		probe_shader_version = RID();
	}
	if (screen_shader_version.is_valid()) {
		screen_shader.version_free(screen_shader_version);
		screen_shader_version = RID();
	}
	irradiance_l0_ping[0] = RID();
	irradiance_l0_ping[1] = RID();
	direction_l1_tex = RID();
	rsm_flux_tex = RID();
	rsm_normal_tex = RID();
	rsm_depth_tex = RID();
	rsm_framebuffer = RID();
	fallback_white_2d = RID();
	history_valid = false;
	rsm_valid = false;
	initialized = false;
}

bool RealtimeHybridGI::should_refresh_rsm(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, uint64_t p_frame) const {
	if (!rsm_valid) {
		return true;
	}
	if (p_cam_origin.distance_squared_to(last_rsm_center) > 64.0f) {
		return true;
	}
	if (p_sun_dir.normalized().dot(last_rsm_sun_dir) < 0.9992f) {
		return true;
	}
	// Low-cost periodic refresh every 8 frames to capture dynamic scene edits.
	return (p_frame & 7u) == 0u;
}

void RealtimeHybridGI::prepare_rsm_view(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, Projection &r_proj, Transform3D &r_xform) {
	const Vector3 z_axis = p_sun_dir.normalized();
	const Vector3 ref_up = (std::abs(z_axis.y) > 0.98f) ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
	const Vector3 x_axis = ref_up.cross(z_axis).normalized();
	const Vector3 y_axis = z_axis.cross(x_axis).normalized();
	const Basis sun_basis(x_axis, y_axis, z_axis);

	// Snap to 2m grid over a 64m x 64m local GI domain around the camera (0.25m/texel @ 256x256 RSM).
	const Vector3 snapped(
			Math::floor(p_cam_origin.x * 0.5f + 0.5f) * 2.0f,
			Math::floor(p_cam_origin.y * 0.25f + 0.5f) * 4.0f,
			Math::floor(p_cam_origin.z * 0.5f + 0.5f) * 2.0f);
	constexpr float RSM_SPAN = 64.0f;
	constexpr float RSM_DEPTH = 256.0f;
	r_xform = Transform3D(sun_basis, snapped + z_axis * (RSM_DEPTH * 0.5f));

	Projection ortho;
	ortho.set_orthogonal(-RSM_SPAN * 0.5f, RSM_SPAN * 0.5f, -RSM_SPAN * 0.5f, RSM_SPAN * 0.5f, 0.0f, RSM_DEPTH);
	r_proj = ortho;
}

void RealtimeHybridGI::mark_rsm_rendered(const Vector3 &p_cam_origin, const Vector3 &p_sun_dir, const Projection &p_proj, const Transform3D &p_xform) {
	Projection flip_bias;
	flip_bias.set_light_bias();
	Projection depth_corr_uv;
	depth_corr_uv.set_depth_correction(false, true, false);
	Projection depth_corr_clip;
	depth_corr_clip.set_depth_correction(false, true, true);
	const Projection inv_xform(p_xform.affine_inverse());
	last_rsm_world_to_uv = flip_bias * depth_corr_uv * p_proj * inv_xform;
	last_rsm_uv_to_world = (depth_corr_clip * p_proj * inv_xform).inverse();
	last_rsm_center = p_cam_origin;
	last_rsm_sun_dir = p_sun_dir.normalized();
	rsm_valid = true;
}

void RealtimeHybridGI::update_world_and_screen_probes(
		uint64_t p_frame,
		Ref<RenderSceneBuffersRD> p_rb,
		const Transform3D &p_cam_transform,
		const Projection &p_cam_projection,
		const Vector3 &p_sun_dir,
		const Color &p_sun_illuminance,
		const Color &p_sky_zenith,
		const Color &p_sky_ground,
		bool p_enable_gi,
		float p_ssao_radius,
		float p_ssao_intensity,
		RID p_prev_color_tex,
		RID p_prev_depth_tex,
		const Projection &p_prev_view_proj,
		bool p_prev_frame_valid,
		AngeUnifiedParamsUBO &r_ubo,
		RID &r_screen_short_range_tex) {
	if (!initialized) {
		initialize();
	}

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *uset_cache = UniformSetCacheRD::get_singleton();
	r_screen_short_range_tex = fallback_white_2d;

	const float spacings[ANGE_GI_CASCADES] = { 1.0f, 4.0f, 16.0f };
	const Vector3 cam_pos = p_cam_transform.origin;

	GiUpdateParamsCPU gp = {};
	copy_proj(last_rsm_world_to_uv, gp.rsm_world_to_uv);
	copy_proj(last_rsm_uv_to_world, gp.rsm_uv_to_world);
	copy_proj(p_prev_view_proj, gp.prev_view_proj);
	copy_proj(p_prev_view_proj.inverse(), gp.prev_inv_view_proj);
	copy_proj(p_prev_view_proj, r_ubo.prev_view_proj);

	for (uint32_t c = 0; c < ANGE_GI_CASCADES; c++) {
		const float step = spacings[c];
		const Vector3 extent(float(ANGE_GI_DIM_X) * step, float(ANGE_GI_DIM_Y) * step, float(ANGE_GI_DIM_Z) * step);
		const Vector3 snapped_center(
				Math::floor(cam_pos.x / step + 0.5f) * step,
				Math::floor(cam_pos.y / step + 0.5f) * step,
				Math::floor(cam_pos.z / step + 0.5f) * step);
		const Vector3 min_corner = snapped_center - extent * 0.5f;

		if (!history_valid) {
			prev_cascade_origins[c] = min_corner;
		}

		gp.prev_cascade_origin_inv_step[c][0] = prev_cascade_origins[c].x;
		gp.prev_cascade_origin_inv_step[c][1] = prev_cascade_origins[c].y;
		gp.prev_cascade_origin_inv_step[c][2] = prev_cascade_origins[c].z;
		gp.prev_cascade_origin_inv_step[c][3] = 1.0f / step;

		gp.cascade_origin_step[c][0] = min_corner.x;
		gp.cascade_origin_step[c][1] = min_corner.y;
		gp.cascade_origin_step[c][2] = min_corner.z;
		gp.cascade_origin_step[c][3] = step;

		r_ubo.gi_cascade_origin_inv_step[c][0] = min_corner.x;
		r_ubo.gi_cascade_origin_inv_step[c][1] = min_corner.y;
		r_ubo.gi_cascade_origin_inv_step[c][2] = min_corner.z;
		r_ubo.gi_cascade_origin_inv_step[c][3] = 1.0f / step;

		r_ubo.gi_cascade_scroll_offset[c][0] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][1] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][2] = 0.0f;
		r_ubo.gi_cascade_scroll_offset[c][3] = step;

		prev_cascade_origins[c] = min_corner;
	}

	const bool prev_tex_ok = p_prev_frame_valid && p_prev_color_tex.is_valid() && p_prev_depth_tex.is_valid();
	const float lum_mult = p_rb.is_valid() ? p_rb->get_luminance_multiplier() : 1.0f;

	r_ubo.gi_params0[0] = 0.95f; // gi_intensity
	r_ubo.gi_params0[1] = 0.38f; // multi_bounce_ao_strength
	r_ubo.gi_params0[2] = p_rb.is_valid() ? 1.0f : 0.0f; // screen_gi_weight
	r_ubo.gi_params0[3] = 0.78f; // specular_occlusion_strength

	r_ubo.gi_sky_ambient_top[0] = p_sky_zenith.r;
	r_ubo.gi_sky_ambient_top[1] = p_sky_zenith.g;
	r_ubo.gi_sky_ambient_top[2] = p_sky_zenith.b;
	r_ubo.gi_sky_ambient_top[3] = p_enable_gi ? 1.0f : 0.0f;

	r_ubo.gi_sky_ambient_ground[0] = p_sky_ground.r;
	r_ubo.gi_sky_ambient_ground[1] = p_sky_ground.g;
	r_ubo.gi_sky_ambient_ground[2] = p_sky_ground.b;
	r_ubo.gi_sky_ambient_ground[3] = prev_tex_ok ? 1.0f : 0.0f;

	if (p_enable_gi) {
		const uint32_t prev_idx = current_ping;
		const uint32_t dst_idx = 1u - current_ping;

		const Vector3 norm_sun = p_sun_dir.normalized();
		const bool sun_jumped = !history_valid || norm_sun.dot(prev_probe_sun_dir) < 0.985f;
		prev_probe_sun_dir = norm_sun;

		gp.sun_dir_and_rsm_valid[0] = p_sun_dir.x;
		gp.sun_dir_and_rsm_valid[1] = p_sun_dir.y;
		gp.sun_dir_and_rsm_valid[2] = p_sun_dir.z;
		gp.sun_dir_and_rsm_valid[3] = rsm_valid ? 1.0f : 0.0f;

		gp.sun_color_and_hysteresis[0] = p_sun_illuminance.r;
		gp.sun_color_and_hysteresis[1] = p_sun_illuminance.g;
		gp.sun_color_and_hysteresis[2] = p_sun_illuminance.b;
		gp.sun_color_and_hysteresis[3] = sun_jumped ? 0.0f : 0.86f;

		gp.sky_top_and_prev_valid[0] = p_sky_zenith.r;
		gp.sky_top_and_prev_valid[1] = p_sky_zenith.g;
		gp.sky_top_and_prev_valid[2] = p_sky_zenith.b;
		gp.sky_top_and_prev_valid[3] = prev_tex_ok ? lum_mult : 0.0f;

		gp.sky_ground_and_frame[0] = p_sky_ground.r;
		gp.sky_ground_and_frame[1] = p_sky_ground.g;
		gp.sky_ground_and_frame[2] = p_sky_ground.b;
		gp.sky_ground_and_frame[3] = float(p_frame & 1023u);

		// Full 96-slice update (32x16x96 = 49,152 probes = 768 workgroups, <0.25ms on mobile/M-series!)
		gp.slice_update_range[0] = 0;
		gp.slice_update_range[1] = int32_t(ANGE_GI_TOTAL_Z);
		gp.slice_update_range[2] = sun_jumped ? 1 : 0;
		gp.slice_update_range[3] = 0;

		rd->buffer_update(probe_params_ubo, 0, sizeof(GiUpdateParamsCPU), &gp);

		RID safe_prev_col = prev_tex_ok ? p_prev_color_tex : fallback_white_2d;
		RID safe_prev_dep = prev_tex_ok ? p_prev_depth_tex : fallback_white_2d;

		RD::Uniform u0(RD::UNIFORM_TYPE_IMAGE, 0, Vector<RID>({ irradiance_l0_ping[dst_idx] }));
		RD::Uniform u1(RD::UNIFORM_TYPE_IMAGE, 1, Vector<RID>({ direction_l1_tex }));
		RD::Uniform u2(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ linear_sampler, irradiance_l0_ping[prev_idx] }));
		RD::Uniform u3(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ linear_sampler, rsm_flux_tex }));
		RD::Uniform u4(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 4, Vector<RID>({ linear_sampler, rsm_normal_tex }));
		RD::Uniform u5(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 5, Vector<RID>({ nearest_sampler, rsm_depth_tex }));
		RD::Uniform u6(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 6, Vector<RID>({ linear_sampler, safe_prev_col }));
		RD::Uniform u7(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 7, Vector<RID>({ nearest_sampler, safe_prev_dep }));
		RD::Uniform u8(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 8, Vector<RID>({ probe_params_ubo }));

		RID shader_rid = probe_shader.version_get_shader(probe_shader_version, 0);
		RID uset = uset_cache->get_cache(shader_rid, 0, u0, u1, u2, u3, u4, u5, u6, u7, u8);

		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, probe_pipeline);
		rd->compute_list_bind_uniform_set(cl, uset, 0);
		rd->compute_list_dispatch_threads(cl, ANGE_GI_DIM_X, ANGE_GI_DIM_Y, ANGE_GI_TOTAL_Z);
		rd->compute_list_end();

		current_ping = dst_idx;
		history_valid = true;
	}

	// Layer 2: Half-Resolution Stratified Horizon GTAO + Short-Range GI
	if (p_rb.is_valid()) {
		const Size2i internal_sz = p_rb->get_internal_size();
		// Align half-res size to multiples of 2 per code standards.
		const Size2i half_sz(
				MAX(2, ((internal_sz.x + 1) / 2 + 1) & ~1),
				MAX(2, ((internal_sz.y + 1) / 2 + 1) & ~1));

		const StringName ctx = SNAME("ange_unified_gi");
		const StringName name_a = SNAME("sr_gi_0");
		const StringName name_b = SNAME("sr_gi_1");
		const uint32_t sr_usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;

		if (!p_rb->has_texture(ctx, name_a) || p_rb->get_texture_slice_size(ctx, name_a, 0) != half_sz) {
			if (p_rb->has_texture(ctx, name_a)) {
				p_rb->clear_context(ctx);
			}
			p_rb->create_texture(ctx, name_a, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, sr_usage, RD::TEXTURE_SAMPLES_1, half_sz);
			p_rb->create_texture(ctx, name_b, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, sr_usage, RD::TEXTURE_SAMPLES_1, half_sz);
			sr_ping = 0;
		}

		sr_ping = 1u - sr_ping;
		const bool flip_sr = (sr_ping != 0u);
		RID sr_dst = p_rb->get_texture(ctx, flip_sr ? name_b : name_a);
		RID sr_hist = p_rb->get_texture(ctx, flip_sr ? name_a : name_b);

		const bool prev_ok = p_prev_frame_valid && p_prev_color_tex.is_valid() && p_prev_depth_tex.is_valid();
		ScreenGiParamsCPU sp = {};
		// p_cam_projection is already depth-corrected for Vulkan/Metal clip space ([0..1] Reversed-Z, Y-down)!
		copy_proj(p_cam_projection, sp.proj_mat);
		copy_proj(p_cam_projection.inverse(), sp.inv_proj_mat);
		sp.out_size_and_valid[0] = half_sz.x;
		sp.out_size_and_valid[1] = half_sz.y;
		sp.out_size_and_valid[2] = prev_ok ? 1 : 0;
		sp.out_size_and_valid[3] = int32_t(p_frame & 1023u);
		sp.radius_and_intensity[0] = CLAMP(p_ssao_radius, 0.35f, 3.0f);
		sp.radius_and_intensity[1] = MAX(p_ssao_intensity, 0.0f);
		sp.radius_and_intensity[2] = p_enable_gi ? (1.0f * lum_mult) : 0.0f;
		sp.radius_and_intensity[3] = prev_ok ? 0.55f : 0.0f;

		rd->buffer_update(screen_params_ubo, 0, sizeof(ScreenGiParamsCPU), &sp);

		RID safe_col = prev_ok ? p_prev_color_tex : fallback_white_2d;
		RID safe_dep = prev_ok ? p_prev_depth_tex : fallback_white_2d;

		RD::Uniform su0(RD::UNIFORM_TYPE_IMAGE, 0, Vector<RID>({ sr_dst }));
		RD::Uniform su1(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 1, Vector<RID>({ linear_sampler, safe_col }));
		RD::Uniform su2(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 2, Vector<RID>({ nearest_sampler, safe_dep }));
		RD::Uniform su3(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 3, Vector<RID>({ linear_sampler, sr_hist }));
		RD::Uniform su4(RD::UNIFORM_TYPE_UNIFORM_BUFFER, 4, Vector<RID>({ screen_params_ubo }));

		RID s_shader = screen_shader.version_get_shader(screen_shader_version, 0);
		RID s_uset = uset_cache->get_cache(s_shader, 0, su0, su1, su2, su3, su4);

		RD::ComputeListID cl = rd->compute_list_begin();
		rd->compute_list_bind_compute_pipeline(cl, screen_pipeline);
		rd->compute_list_bind_uniform_set(cl, s_uset, 0);
		rd->compute_list_dispatch_threads(cl, half_sz.x, half_sz.y, 1);
		rd->compute_list_end();

		r_screen_short_range_tex = sr_dst;
	}
}

} // namespace RendererSceneRenderImplementation
