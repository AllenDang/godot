/**************************************************************************/
/*  pvsc_shadow_system.cpp                                                */
/**************************************************************************/

#include "pvsc_shadow_system.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include <cstring>

namespace RendererSceneRenderImplementation {

namespace {

static void store_projection_std140(const Projection &p_proj, float *r_dst) {
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			r_dst[i * 4 + j] = p_proj.columns[i][j];
		}
	}
}

static Basis build_stable_sun_basis(const Vector3 &p_dir_to_light) {
	// Light looks along -Z in Godot view space, so +Z points toward the light source.
	const Vector3 z_axis = p_dir_to_light.normalized();
	const Vector3 ref_up = (std::abs(z_axis.y) > 0.98f) ? Vector3(0.0f, 0.0f, 1.0f) : Vector3(0.0f, 1.0f, 0.0f);
	const Vector3 x_axis = ref_up.cross(z_axis).normalized();
	const Vector3 y_axis = z_axis.cross(x_axis).normalized();
	return Basis(x_axis, y_axis, z_axis);
}

static AABB build_ortho_shaft_aabb(const Transform3D &p_light_xform, float p_half_span, float p_z_extent) {
	AABB shaft_aabb;
	bool first_corner = true;
	for (int cz = 0; cz < 2; cz++) {
		for (int cy = 0; cy < 2; cy++) {
			for (int cx = 0; cx < 2; cx++) {
				const Vector3 lp(cx ? p_half_span : -p_half_span, cy ? p_half_span : -p_half_span, cz ? -p_z_extent : 0.0f);
				const Vector3 wp = p_light_xform.xform(lp);
				if (first_corner) {
					shaft_aabb.position = wp;
					shaft_aabb.size = Vector3();
					first_corner = false;
				} else {
					shaft_aabb.expand_to(wp);
				}
			}
		}
	}
	return shaft_aabb;
}

} // namespace

uint64_t PvscShadowSystem::_hash_sun_direction(const Vector3 &p_sun_dir) {
	// Quantize to ~0.06 degree steps so tiny floating-point jitter never invalidates cached static slices.
	const int32_t qx = int32_t(Math::round(p_sun_dir.x * 1024.0f));
	const int32_t qy = int32_t(Math::round(p_sun_dir.y * 1024.0f));
	const int32_t qz = int32_t(Math::round(p_sun_dir.z * 1024.0f));
	uint64_t h = uint64_t(uint32_t(qx)) * 73856093ull;
	h ^= uint64_t(uint32_t(qy)) * 19349663ull;
	h ^= uint64_t(uint32_t(qz)) * 83492791ull;
	return h;
}

void PvscShadowSystem::initialize() {
	if (initialized) {
		return;
	}
	RD *rd = RD::get_singleton();

	// 1. Allocate 1024x1024 x 8 D32_SFLOAT Seamless Shadow Pool (zero D16 quantization rings, 2^N aligned).
	{
		RD::TextureFormat tf;
		const uint32_t usage = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		tf.format = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D32_SFLOAT, usage)
				? RD::DATA_FORMAT_D32_SFLOAT
				: RD::DATA_FORMAT_D16_UNORM;
		tf.width = ANGE_PVSC_PAGE_RES;
		tf.height = ANGE_PVSC_PAGE_RES;
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.array_layers = ANGE_PVSC_POOL_PAGES;
		tf.mipmaps = 1;
		tf.usage_bits = usage;
		page_pool_texture = rd->texture_create(tf, RD::TextureView());

		for (uint32_t s = 0; s < ANGE_PVSC_POOL_PAGES; s++) {
			slice_views[s] = rd->texture_create_shared_from_slice(RD::TextureView(), page_pool_texture, s, 0, 1, RD::TEXTURE_SLICE_2D, 1);
			Vector<RID> fb_att;
			fb_att.push_back(slice_views[s]);
			slice_framebuffers[s] = rd->framebuffer_create(fb_att);
			pool_slots[s] = PhysicalPageSlot();
		}
	}

	// 2. Allocate 2x2 x 4 R32_UINT Virtual Page Table (2^N aligned).
	{
		RD::TextureFormat tf;
		tf.format = RD::DATA_FORMAT_R32_UINT;
		tf.width = ANGE_PVSC_PAGE_GRID;
		tf.height = ANGE_PVSC_PAGE_GRID;
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.array_layers = ANGE_PVSC_RING_COUNT;
		tf.mipmaps = 1;
		tf.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
		page_table_texture = rd->texture_create(tf, RD::TextureView());
	}

	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		for (uint32_t y = 0; y < ANGE_PVSC_PAGE_GRID; y++) {
			for (uint32_t x = 0; x < ANGE_PVSC_PAGE_GRID; x++) {
				final_slice_table[r][y][x] = 0xFFFFFFFFu;
			}
		}
	}
	upload_page_table();

	// 3. Screen-depth page marking compute shader & buffers.
	{
		Vector<String> variants;
		variants.push_back("");
		mark_shader.initialize(variants);
		mark_shader_version = mark_shader.version_create();
		mark_pipeline = rd->compute_pipeline_create(mark_shader.version_get_shader(mark_shader_version, 0));

		page_vis_buffer = rd->storage_buffer_create(8 * sizeof(uint32_t));
		mark_params_ubo = rd->uniform_buffer_create(336);

		RD::SamplerState ss;
		ss.mag_filter = RD::SAMPLER_FILTER_NEAREST;
		ss.min_filter = RD::SAMPLER_FILTER_NEAREST;
		nearest_sampler = rd->sampler_create(ss);
	}

	initialized = true;
}

void PvscShadowSystem::free() {
	if (!initialized) {
		return;
	}
	RD *rd = RD::get_singleton();
	for (uint32_t s = 0; s < ANGE_PVSC_POOL_PAGES; s++) {
		if (slice_views[s].is_valid()) {
			rd->free_rid(slice_views[s]);
			slice_views[s] = RID();
		}
		slice_framebuffers[s] = RID();
	}
	if (page_pool_texture.is_valid()) {
		rd->free_rid(page_pool_texture);
		page_pool_texture = RID();
	}
	if (page_table_texture.is_valid()) {
		rd->free_rid(page_table_texture);
		page_table_texture = RID();
	}
	if (mark_pipeline.is_valid()) {
		rd->free_rid(mark_pipeline);
		mark_pipeline = RID();
	}
	if (mark_shader_version.is_valid()) {
		mark_shader.version_free(mark_shader_version);
		mark_shader_version = RID();
	}
	if (page_vis_buffer.is_valid()) {
		rd->free_rid(page_vis_buffer);
		page_vis_buffer = RID();
	}
	if (mark_params_ubo.is_valid()) {
		rd->free_rid(mark_params_ubo);
		mark_params_ubo = RID();
	}
	if (nearest_sampler.is_valid()) {
		rd->free_rid(nearest_sampler);
		nearest_sampler = RID();
	}
	initialized = false;
}

uint32_t PvscShadowSystem::_allocate_slice(uint64_t p_frame, bool p_for_dynamic) {
	// Slices 0..3: Dedicated Static Cached Rings; Slices 4..6: Dynamic Copy-On-Write Overlays; Slice 7: Character Close-Up.
	const uint32_t begin_idx = p_for_dynamic ? 4u : 0u;
	const uint32_t end_idx = p_for_dynamic ? ANGE_PVSC_CHAR_SLICE : 4u;

	uint32_t best_idx = begin_idx;
	uint64_t oldest_frame = UINT64_MAX;
	for (uint32_t s = begin_idx; s < end_idx; s++) {
		if (!pool_slots[s].valid_static && !pool_slots[s].is_dynamic_overlay) {
			best_idx = s;
			break;
		}
		if (pool_slots[s].last_used_frame < p_frame && pool_slots[s].last_used_frame < oldest_frame) {
			oldest_frame = pool_slots[s].last_used_frame;
			best_idx = s;
		}
	}

	PhysicalPageSlot &evicted = pool_slots[best_idx];
	evicted = PhysicalPageSlot();
	evicted.last_used_frame = p_frame;
	return best_idx;
}

void PvscShadowSystem::clear_all_pages(AngeUnifiedParamsUBO &r_ubo) {
	r_ubo.pvsc_params0[0] = 1.0f / float(ANGE_PVSC_PAGE_RES);
	r_ubo.pvsc_params0[1] = float(ANGE_PVSC_PAGE_GRID);
	r_ubo.pvsc_params0[2] = -1.0f;
	r_ubo.pvsc_params0[3] = 0.0f;
	r_ubo.pvsc_sun_dir_pad[3] = 0.0f;
	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		r_ubo.pvsc_ring_center_inv_span[r][3] = -1.0f;
	}
}

void PvscShadowSystem::plan_directional_pages(
		uint64_t p_frame,
		const Transform3D &p_cam_transform,
		const Projection &p_cam_projection,
		const Vector3 &p_sun_dir_to_light,
		float p_max_shadow_distance,
		float p_soft_filter_radius,
		float p_shadow_bias,
		float p_normal_bias,
		float p_sun_angular_tan,
		bool p_has_dynamic_casters_near,
		const AABB *p_character_focus_aabb,
		AngeUnifiedParamsUBO &r_ubo,
		LocalVector<PageRenderJob> &r_jobs) {
	if (!initialized) {
		initialize();
	}
	r_jobs.clear();

	const Vector3 sun_dir = p_sun_dir_to_light.normalized();
	const uint64_t sun_sig = _hash_sun_direction(sun_dir);
	const Basis sun_basis = build_stable_sun_basis(sun_dir);
	const float near_budget = CLAMP(p_max_shadow_distance, 20.0f, 512.0f);
	// Keep tall architectural landmarks & canyon walls shadowed cleanly out to vista range
	// at zero steady-state draw cost thanks to cached outer static rings!
	const float far_shadow_dist = MAX(near_budget * 2.5f, 96.0f);

	// 4 Concentric Light-Space Texel-Snapped Seamless 1024x1024 D32_SFLOAT Rings:
	//   Ring 0: ~13-18m (1.3cm/texel ultra-crisp near shadow)
	//   Ring 1: ~36-52m (3.5cm/texel mid-ground vehicles & structures)
	//   Ring 2: ~96-128m (9.3cm/texel tall towers, cliffs & trees)
	//   Ring 3: ~216-280m (cached far-vista silhouettes)
	const float base_spans[ANGE_PVSC_RING_COUNT] = {
		CLAMP(near_budget * 0.42f, 12.0f, 20.0f),
		CLAMP(near_budget * 1.15f, 36.0f, 56.0f),
		CLAMP(far_shadow_dist * 1.05f, 96.0f, 144.0f),
		CLAMP(far_shadow_dist * 2.25f, 192.0f, 320.0f),
	};

	r_ubo.pvsc_params0[0] = 1.0f / float(ANGE_PVSC_PAGE_RES);
	r_ubo.pvsc_params0[1] = float(ANGE_PVSC_PAGE_GRID);
	r_ubo.pvsc_params0[2] = -1.0f;
	r_ubo.pvsc_params0[3] = float(ANGE_PVSC_RING_COUNT);

	r_ubo.pvsc_params1[0] = CLAMP(p_soft_filter_radius, 1.15f, 4.0f);
	r_ubo.pvsc_params1[1] = 0.32f; // 32cm screen-space jittered contact micro-shadow
	r_ubo.pvsc_params1[2] = CLAMP(p_normal_bias, 0.65f, 2.5f); // texel-relative perpendicular normal bias scale
	r_ubo.pvsc_params1[3] = far_shadow_dist;

	r_ubo.pvsc_sun_dir_pad[0] = sun_dir.x;
	r_ubo.pvsc_sun_dir_pad[1] = sun_dir.y;
	r_ubo.pvsc_sun_dir_pad[2] = sun_dir.z;

	r_ubo.cloud_shadow_origin_inv_span[0] = 0.003125f; // default char texel size (overwritten below if char active)
	r_ubo.cloud_shadow_origin_inv_span[1] = 1.0f / 64.0f; // default char inv_z_extent
	r_ubo.cloud_shadow_origin_inv_span[2] = CLAMP(p_shadow_bias, 0.002f, 0.15f);
	r_ubo.cloud_shadow_origin_inv_span[3] = CLAMP(p_sun_angular_tan, 0.018f, 0.085f);

	const Vector3 cam_origin = p_cam_transform.origin;
	const Vector3 cam_fwd = -p_cam_transform.basis.get_column(Vector3::AXIS_Z).normalized();

	Projection flip_bias;
	flip_bias.set_light_bias();
	Projection depth_correction;
	depth_correction.set_depth_correction(false, true, false); // Reversed-Z [1..0] matching COMPARE_OP_GREATER shadow pass

	for (uint32_t s = 4u; s < ANGE_PVSC_CHAR_SLICE; s++) {
		pool_slots[s].is_dynamic_overlay = false;
	}
	current_sun_signature = sun_sig;

	const Vector3 axis_x = sun_basis.get_column(Vector3::AXIS_X);
	const Vector3 axis_y = sun_basis.get_column(Vector3::AXIS_Y);
	const Vector3 axis_z = sun_basis.get_column(Vector3::AXIS_Z);

	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		const float span = base_spans[r];
		const float texel_world_m = span / float(ANGE_PVSC_PAGE_RES);
		// Snap ring center to 32-texel light-space quanta (2^5 texels):
		//   1) Zero sub-texel shadow edge shimmer during camera rotation/movement,
		//   2) Cached static slices 0..3 stay valid across tens of frames of player travel!
		const float snap_quantum = texel_world_m * 32.0f;
		const float lead = (r == 0) ? 4.2f : ((r == 1) ? 9.5f : span * 0.16f);
		const Vector3 focus = cam_origin + cam_fwd * lead;
		const int32_t center_ix = int32_t(Math::floor(axis_x.dot(focus) / snap_quantum + 0.5f));
		const int32_t center_iy = int32_t(Math::floor(axis_y.dot(focus) / snap_quantum + 0.5f));
		const int32_t center_iz = int32_t(Math::floor(axis_z.dot(cam_origin) / 32.0f + 0.5f));
		const Vector3 ring_center = axis_x * (float(center_ix) * snap_quantum) + axis_y * (float(center_iy) * snap_quantum) + axis_z * (float(center_iz) * 32.0f);

		const float z_extent = CLAMP(span * 2.4f, 96.0f, 320.0f);
		const Transform3D ring_light_xform(sun_basis, ring_center + sun_dir * (z_extent * 0.5f));
		Projection ring_ortho;
		ring_ortho.set_orthogonal(-span * 0.5f, span * 0.5f, -span * 0.5f, span * 0.5f, 0.0f, z_extent);
		const Projection ring_uv_matrix = flip_bias * depth_correction * ring_ortho * Projection(ring_light_xform.affine_inverse());
		store_projection_std140(ring_uv_matrix, r_ubo.pvsc_ring_matrices[r]);

		const AABB shaft_aabb = build_ortho_shaft_aabb(ring_light_xform, span * 0.5f, z_extent);

		// Dedicated static cache slot `r` (0..3) never evicts other rings!
		const uint32_t static_slice = r;
		PhysicalPageSlot &slot = pool_slots[static_slice];
		const bool cache_hit = slot.valid_static &&
				slot.ring == r &&
				slot.world_page_x == center_ix &&
				slot.world_page_y == center_iy &&
				slot.world_snap_z == center_iz &&
				slot.sun_signature == sun_sig;

		slot.ring = r;
		slot.world_page_x = center_ix;
		slot.world_page_y = center_iy;
		slot.world_snap_z = center_iz;
		slot.last_used_frame = p_frame;

		if (!cache_hit) {
			slot.valid_static = true;
			slot.sun_signature = sun_sig;

			PageRenderJob job;
			job.ring = r;
			job.physical_slice = static_slice;
			job.static_only = true;
			job.projection = ring_ortho;
			job.light_transform = ring_light_xform;
			job.world_bounds = shaft_aabb;
			job.slice_framebuffer = slice_framebuffers[static_slice];
			r_jobs.push_back(job);
		}

		uint32_t resolved_slice = static_slice;
		// Copy-On-Write dynamic overlay for Ring 0 & Ring 1 when dynamic casters are nearby:
		if (p_has_dynamic_casters_near && r <= 1u) {
			const uint32_t dyn_slice = 4u + r; // Slice 4 for Ring 0, Slice 5 for Ring 1
			pool_slots[dyn_slice].is_dynamic_overlay = true;
			pool_slots[dyn_slice].last_used_frame = p_frame;

			PageRenderJob dyn_job;
			dyn_job.ring = r;
			dyn_job.physical_slice = dyn_slice;
			dyn_job.copy_from_static_slice = static_slice;
			dyn_job.dynamic_only = true;
			dyn_job.projection = ring_ortho;
			dyn_job.light_transform = ring_light_xform;
			dyn_job.world_bounds = shaft_aabb;
			dyn_job.slice_framebuffer = slice_framebuffers[dyn_slice];
			r_jobs.push_back(dyn_job);
			resolved_slice = dyn_slice;
		}

		r_ubo.pvsc_ring_center_inv_span[r][0] = span;
		r_ubo.pvsc_ring_center_inv_span[r][1] = texel_world_m;
		r_ubo.pvsc_ring_center_inv_span[r][2] = 1.0f / z_extent;
		r_ubo.pvsc_ring_center_inv_span[r][3] = float(resolved_slice);

		for (uint32_t py = 0; py < ANGE_PVSC_PAGE_GRID; py++) {
			for (uint32_t px = 0; px < ANGE_PVSC_PAGE_GRID; px++) {
				final_slice_table[r][py][px] = resolved_slice;
			}
		}
	}

	// Dedicated 1024x1024 D32_SFLOAT Character 3.1mm Close-Up Slice (Slice 7), light-space texel-snapped:
	if (p_character_focus_aabb != nullptr && p_character_focus_aabb->size.length_squared() > 0.01f) {
		const float char_span = CLAMP(MAX(p_character_focus_aabb->get_longest_axis_size() * 1.65f, 3.2f), 2.5f, 5.5f);
		const float char_texel = char_span / float(ANGE_PVSC_PAGE_RES);
		const Vector3 raw_center = p_character_focus_aabb->get_center();
		// Snap character ortho box in light-space X/Y to exact texel grid so idle character shadows never shimmer:
		const float cx = Math::floor(axis_x.dot(raw_center) / char_texel + 0.5f) * char_texel;
		const float cy = Math::floor(axis_y.dot(raw_center) / char_texel + 0.5f) * char_texel;
		const float cz = Math::floor(axis_z.dot(raw_center) * 0.5f + 0.5f) * 2.0f;
		const Vector3 char_center = axis_x * cx + axis_y * cy + axis_z * cz;

		const float char_z = 64.0f;
		const Transform3D char_light_xform(sun_basis, char_center + sun_dir * (char_z * 0.5f));
		Projection char_ortho;
		char_ortho.set_orthogonal(-char_span * 0.5f, char_span * 0.5f, -char_span * 0.5f, char_span * 0.5f, 0.0f, char_z);
		const Projection char_uv_mat = flip_bias * depth_correction * char_ortho * Projection(char_light_xform.affine_inverse());
		store_projection_std140(char_uv_mat, r_ubo.pvsc_char_matrix);
		r_ubo.pvsc_params0[2] = float(ANGE_PVSC_CHAR_SLICE);
		r_ubo.cloud_shadow_origin_inv_span[0] = char_texel;
		r_ubo.cloud_shadow_origin_inv_span[1] = 1.0f / char_z;

		PageRenderJob char_job;
		char_job.physical_slice = ANGE_PVSC_CHAR_SLICE;
		char_job.is_character_closeup = true;
		char_job.projection = char_ortho;
		char_job.light_transform = char_light_xform;
		char_job.world_bounds = build_ortho_shaft_aabb(char_light_xform, char_span * 0.5f, char_z);
		char_job.slice_framebuffer = slice_framebuffers[ANGE_PVSC_CHAR_SLICE];
		r_jobs.push_back(char_job);
	}

	upload_page_table();
}

void PvscShadowSystem::upload_page_table() {
	RD *rd = RD::get_singleton();
	Vector<uint8_t> layer_bytes;
	layer_bytes.resize(ANGE_PVSC_PAGE_GRID * ANGE_PVSC_PAGE_GRID * sizeof(uint32_t));
	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		memcpy(layer_bytes.ptrw(), final_slice_table[r], layer_bytes.size());
		rd->texture_update(page_table_texture, r, layer_bytes);
	}
}

} // namespace RendererSceneRenderImplementation
