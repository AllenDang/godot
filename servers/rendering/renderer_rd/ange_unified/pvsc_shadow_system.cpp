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

} // namespace

uint64_t PvscShadowSystem::_hash_sun_direction(const Vector3 &p_sun_dir) {
	// Quantize to ~0.12 degree steps so tiny floating-point jitter never invalidates cached static pages.
	const int32_t qx = int32_t(Math::round(p_sun_dir.x * 512.0f));
	const int32_t qy = int32_t(Math::round(p_sun_dir.y * 512.0f));
	const int32_t qz = int32_t(Math::round(p_sun_dir.z * 512.0f));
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

	// 1. Allocate 512x512 x 32 D16_UNORM Physical Shadow Page Pool (16 MiB total, 2^N aligned).
	{
		RD::TextureFormat tf;
		tf.format = rd->texture_is_format_supported_for_usage(RD::DATA_FORMAT_D16_UNORM, RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT)
				? RD::DATA_FORMAT_D16_UNORM
				: RD::DATA_FORMAT_D32_SFLOAT;
		tf.width = ANGE_PVSC_PAGE_RES;
		tf.height = ANGE_PVSC_PAGE_RES;
		tf.texture_type = RD::TEXTURE_TYPE_2D_ARRAY;
		tf.array_layers = ANGE_PVSC_POOL_PAGES;
		tf.mipmaps = 1;
		tf.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
		page_pool_texture = rd->texture_create(tf, RD::TextureView());

		for (uint32_t s = 0; s < ANGE_PVSC_POOL_PAGES; s++) {
			slice_views[s] = rd->texture_create_shared_from_slice(RD::TextureView(), page_pool_texture, s, 0, 1, RD::TEXTURE_SLICE_2D, 1);
			Vector<RID> fb_att;
			fb_att.push_back(slice_views[s]);
			slice_framebuffers[s] = rd->framebuffer_create(fb_att);
			pool_slots[s] = PhysicalPageSlot();
		}
	}

	// 2. Allocate 8x8 x 4 R32_UINT Virtual Page Table.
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
	// Slices 0..23: Static cached pool; Slices 24..30: Dynamic Copy-On-Write active pool; Slice 31: Character Close-up.
	const uint32_t begin_idx = p_for_dynamic ? 24u : 0u;
	const uint32_t end_idx = p_for_dynamic ? ANGE_PVSC_CHAR_SLICE : 24u;

	uint32_t best_idx = begin_idx;
	uint64_t oldest_frame = UINT64_MAX;
	for (uint32_t s = begin_idx; s < end_idx; s++) {
		if (!pool_slots[s].valid_static && !pool_slots[s].is_dynamic_overlay) {
			best_idx = s;
			break;
		}
		// Never evict a slice already claimed by an active page in the current frame!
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
}

void PvscShadowSystem::plan_directional_pages(
		uint64_t p_frame,
		const Transform3D &p_cam_transform,
		const Projection &p_cam_projection,
		const Vector3 &p_sun_dir_to_light,
		float p_max_shadow_distance,
		float p_soft_filter_radius,
		float p_normal_bias,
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
	const float max_dist = CLAMP(p_max_shadow_distance, 16.0f, 512.0f);

	// 4 Concentric Light-Space Snapped Rings (2x2 pages x 512^2 = 1024^2 per ring -> 16 active pages <= 24 static pool!):
	const float base_spans[ANGE_PVSC_RING_COUNT] = {
		MIN(20.0f, max_dist * 0.25f),
		MIN(56.0f, max_dist * 0.65f),
		MIN(128.0f, max_dist * 1.25f),
		max_dist * 2.2f
	};

	r_ubo.pvsc_params0[0] = 1.0f / float(ANGE_PVSC_PAGE_RES);
	r_ubo.pvsc_params0[1] = float(ANGE_PVSC_PAGE_GRID);
	r_ubo.pvsc_params0[2] = -1.0f;
	r_ubo.pvsc_params0[3] = float(ANGE_PVSC_RING_COUNT);

	r_ubo.pvsc_params1[0] = CLAMP(p_soft_filter_radius, 0.75f, 3.5f);
	r_ubo.pvsc_params1[1] = 0.28f; // 28cm screen-space depth contact micro-shadow
	r_ubo.pvsc_params1[2] = MAX(p_normal_bias, 0.015f);
	r_ubo.pvsc_params1[3] = max_dist;

	r_ubo.pvsc_sun_dir_pad[0] = sun_dir.x;
	r_ubo.pvsc_sun_dir_pad[1] = sun_dir.y;
	r_ubo.pvsc_sun_dir_pad[2] = sun_dir.z;

	const Vector3 cam_origin = p_cam_transform.origin;
	const Vector3 cam_fwd = -p_cam_transform.basis.get_column(Vector3::AXIS_Z).normalized();

	Projection flip_bias;
	flip_bias.set_light_bias();
	Projection depth_correction;
	depth_correction.set_depth_correction(false, true, false); // Maps OpenGL Z [-1..1] -> [+1..-1], then flip_bias -> [1..0] matching shadow pass!

	// Reset per-frame final virtual page table & dynamic overlays.
	for (uint32_t s = 24; s < ANGE_PVSC_CHAR_SLICE; s++) {
		pool_slots[s].is_dynamic_overlay = false;
	}
	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		for (uint32_t y = 0; y < ANGE_PVSC_PAGE_GRID; y++) {
			for (uint32_t x = 0; x < ANGE_PVSC_PAGE_GRID; x++) {
				final_slice_table[r][y][x] = 0xFFFFFFFFu;
			}
		}
	}

	uint32_t static_renders_budget = (current_sun_signature == 0) ? 24u : 8u;
	current_sun_signature = sun_sig;

	const Vector3 axis_x = sun_basis.get_column(Vector3::AXIS_X);
	const Vector3 axis_y = sun_basis.get_column(Vector3::AXIS_Y);
	const Vector3 axis_z = sun_basis.get_column(Vector3::AXIS_Z);

	for (uint32_t r = 0; r < ANGE_PVSC_RING_COUNT; r++) {
		const float span = MAX(base_spans[r], 8.0f);
		const float page_world_span = span / float(ANGE_PVSC_PAGE_GRID);
		// Snap ring center in light-space (X_light, Y_light) to exact multiples of page_world_span
		// so every 512x512 page stays 100% world-locked (zero sub-texel shimmer and 100% scroll reuse)!
		const float lead = (r == 0) ? 3.5f : span * 0.18f;
		const Vector3 focus = cam_origin + cam_fwd * lead;
		const int32_t center_ix = int32_t(Math::floor(axis_x.dot(focus) / page_world_span + 0.5f));
		const int32_t center_iy = int32_t(Math::floor(axis_y.dot(focus) / page_world_span + 0.5f));
		const int32_t center_iz = int32_t(Math::floor(axis_z.dot(cam_origin) / 32.0f + 0.5f));
		const Vector3 ring_center = axis_x * (float(center_ix) * page_world_span) + axis_y * (float(center_iy) * page_world_span) + axis_z * (float(center_iz) * 32.0f);

		r_ubo.pvsc_ring_center_inv_span[r][0] = ring_center.x;
		r_ubo.pvsc_ring_center_inv_span[r][1] = ring_center.z;
		r_ubo.pvsc_ring_center_inv_span[r][2] = span;
		r_ubo.pvsc_ring_center_inv_span[r][3] = 1.0f / span;

		const float z_extent = MAX(span * 2.5f, 256.0f);
		const Transform3D ring_light_xform(sun_basis, ring_center + sun_dir * (z_extent * 0.5f));
		Projection ring_ortho;
		ring_ortho.set_orthogonal(-span * 0.5f, span * 0.5f, -span * 0.5f, span * 0.5f, 0.0f, z_extent);
		const Projection ring_uv_matrix = flip_bias * depth_correction * ring_ortho * Projection(ring_light_xform.affine_inverse());
		store_projection_std140(ring_uv_matrix, r_ubo.pvsc_ring_matrices[r]);

		const int half_grid = int(ANGE_PVSC_PAGE_GRID / 2);
		for (int py = 0; py < int(ANGE_PVSC_PAGE_GRID); py++) {
			for (int px = 0; px < int(ANGE_PVSC_PAGE_GRID); px++) {
				const int32_t world_px = center_ix - half_grid + px;
				const int32_t world_py = center_iy - half_grid + py;

				const float u0 = (float(px) / float(ANGE_PVSC_PAGE_GRID) - 0.5f) * span;
				const float u1 = (float(px + 1) / float(ANGE_PVSC_PAGE_GRID) - 0.5f) * span;
				const float v0 = (float(py) / float(ANGE_PVSC_PAGE_GRID) - 0.5f) * span;
				const float v1 = (float(py + 1) / float(ANGE_PVSC_PAGE_GRID) - 0.5f) * span;

				Transform3D page_light_xform = ring_light_xform;
				Projection page_proj;
				page_proj.set_orthogonal(u0, u1, v0, v1, 0.0f, z_extent);

				AABB shaft_aabb;
				bool first_corner = true;
				for (int cz = 0; cz < 2; cz++) {
					for (int cy = 0; cy < 2; cy++) {
						for (int cx = 0; cx < 2; cx++) {
							const Vector3 lp(cx ? u1 : u0, cy ? v1 : v0, cz ? -z_extent : 0.0f);
							const Vector3 wp = page_light_xform.xform(lp);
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

				uint32_t static_slice = 0xFFFFFFFFu;
				for (uint32_t s = 0; s < 24u; s++) {
					const PhysicalPageSlot &cand = pool_slots[s];
					if (cand.valid_static && cand.ring == r && cand.world_page_x == world_px && cand.world_page_y == world_py && cand.world_snap_z == center_iz) {
						static_slice = s;
						break;
					}
				}

				bool needs_static_render = false;
				if (static_slice == 0xFFFFFFFFu) {
					static_slice = _allocate_slice(p_frame, false);
					needs_static_render = true;
				} else if (pool_slots[static_slice].sun_signature != sun_sig && static_renders_budget > 0) {
					needs_static_render = true;
					static_renders_budget--;
				}

				PhysicalPageSlot &slot = pool_slots[static_slice];
				slot.ring = r;
				slot.world_page_x = world_px;
				slot.world_page_y = world_py;
				slot.world_snap_z = center_iz;
				slot.last_used_frame = p_frame;

				if (needs_static_render) {
					slot.valid_static = true;
					slot.sun_signature = sun_sig;

					PageRenderJob job;
					job.ring = r;
					job.page_x = uint32_t(px);
					job.page_y = uint32_t(py);
					job.physical_slice = static_slice;
					job.static_only = true;
					job.projection = page_proj;
					job.light_transform = page_light_xform;
					job.world_bounds = shaft_aabb;
					job.slice_framebuffer = slice_framebuffers[static_slice];
					r_jobs.push_back(job);
				}

				uint32_t resolved_slice = static_slice;
				// Copy-On-Write dynamic overlay for Ring 0 pages when dynamic casters are active:
				if (p_has_dynamic_casters_near && r == 0) {
					const uint32_t dyn_slice = _allocate_slice(p_frame, true);
					pool_slots[dyn_slice].is_dynamic_overlay = true;
					pool_slots[dyn_slice].last_used_frame = p_frame;

					PageRenderJob dyn_job;
					dyn_job.ring = r;
					dyn_job.page_x = uint32_t(px);
					dyn_job.page_y = uint32_t(py);
					dyn_job.physical_slice = dyn_slice;
					dyn_job.copy_from_static_slice = static_slice;
					dyn_job.dynamic_only = true;
					dyn_job.projection = page_proj;
					dyn_job.light_transform = page_light_xform;
					dyn_job.world_bounds = shaft_aabb;
					dyn_job.slice_framebuffer = slice_framebuffers[dyn_slice];
					r_jobs.push_back(dyn_job);
					resolved_slice = dyn_slice;
				}

				final_slice_table[r][py][px] = resolved_slice;
			}
		}
	}

	// Dedicated Character 2-4mm Close-Up Slice (Slice 31):
	if (p_character_focus_aabb != nullptr && p_character_focus_aabb->size.length_squared() > 0.01f) {
		const Vector3 char_center = p_character_focus_aabb->get_center();
		const float char_span = CLAMP(MAX(p_character_focus_aabb->get_longest_axis_size() * 1.35f, 2.5f), 2.0f, 5.0f);
		const float char_z = 64.0f;
		const Transform3D char_light_xform(sun_basis, char_center + sun_dir * (char_z * 0.5f));
		Projection char_ortho;
		char_ortho.set_orthogonal(-char_span * 0.5f, char_span * 0.5f, -char_span * 0.5f, char_span * 0.5f, 0.0f, char_z);
		const Projection char_proj = char_ortho;
		const Projection char_uv_mat = flip_bias * depth_correction * char_proj * Projection(char_light_xform.affine_inverse());
		store_projection_std140(char_uv_mat, r_ubo.pvsc_char_matrix);
		r_ubo.pvsc_params0[2] = float(ANGE_PVSC_CHAR_SLICE);

		PageRenderJob char_job;
		char_job.physical_slice = ANGE_PVSC_CHAR_SLICE;
		char_job.is_character_closeup = true;
		char_job.projection = char_proj;
		char_job.light_transform = char_light_xform;
		char_job.world_bounds = p_character_focus_aabb->grow(char_span);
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
