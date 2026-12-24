/**************************************************************************/
/*  particles_external_guard.cpp                                          */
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

#include "particles_external_guard.h"

#include "servers/rendering/renderer_rd/storage_rd/external_output_config.h"
#include "servers/rendering/rendering_server.h"

namespace RendererRD {

Error ParticlesExternalGuard::_require_main_render_thread() const {
#ifdef TESTS_ENABLED
	if (standalone_rd_test_owner) {
		return RD::get_singleton() != nullptr ? OK : ERR_UNAVAILABLE;
	}
#endif
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!rs || !rs->is_on_render_thread() || !RD::get_singleton() || rs->get_rendering_device() != RD::get_singleton()) {
		return ERR_UNAVAILABLE;
	}
	return OK;
}

Error ParticlesExternalGuard::_clear_pipeline_prefix() {
	ready = false;
	supports_fused = false;
	RD *rd = RD::get_singleton();
	for (int i = MODE_COUNT - 1; i >= 0; i--) {
		mode_failed[i] = false;
		if (pipelines[i].is_valid()) {
			if (rd && rd->compute_pipeline_is_valid(pipelines[i])) {
				rd->free_rid(pipelines[i]);
			}
			pipelines[i] = RID();
		}
	}
	if (shader_version.is_valid()) {
		if (!shader->version_free(shader_version)) {
			return ERR_BUG;
		}
		shader_version = RID();
	}
	return OK;
}

ParticlesExternalGuard::~ParticlesExternalGuard() {
	if (shader) {
		// No scheduler or completion guess is introduced here. A wrong-thread
		// destruction is an owner bug; retain native objects rather than free them
		// off-thread via ShaderRD's destructor. The owner must release on main RT.
		ERR_FAIL_COND_MSG(_require_main_render_thread() != OK, "External guard pipelines must be retired and destroyed by their main-RD owner on the render thread.");
		ERR_FAIL_COND_MSG(_clear_pipeline_prefix() != OK, "External guard shader version could not be released.");
		memdelete(shader);
	}
}

Error ParticlesExternalGuard::_prepare_pipelines_impl() {
	if (ready) {
		return OK;
	}
	if (shader_version.is_valid() && _clear_pipeline_prefix() != OK) {
		return ERR_BUG;
	}
	RD *rd = RD::get_singleton();
	if (!rd ||
			rd->limit_get(RD::LIMIT_MAX_PUSH_CONSTANT_SIZE) < sizeof(PushConstant) ||
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET) < MAX_STAGE_STORAGE_BUFFERS ||
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE) < MAX_STAGE_STORAGE_BUFFERS ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X) < 64 ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS) < 64 ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X) == 0) {
		return ERR_UNAVAILABLE;
	}
	if (!initialized) {
		Vector<ShaderRD::VariantDefine> modes;
		modes.push_back(ShaderRD::VariantDefine(INIT, "\n#define MODE_INIT\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE, "\n#define MODE_VALIDATE\n", false));
		modes.push_back(ShaderRD::VariantDefine(FINALIZE, "\n#define MODE_FINALIZE\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_EMPTY, "\n#define MODE_INIT\n#define MODE_EMPTY\n", false));
		modes.push_back(ShaderRD::VariantDefine(FINALIZE_EMPTY, "\n#define MODE_FINALIZE\n#define MODE_EMPTY\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_NO_MOTION, "\n#define MODE_INIT\n#define MOTION_DISABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE_NO_MOTION, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(FINALIZE_NO_MOTION, "\n#define MODE_FINALIZE\n#define MOTION_DISABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_AUX, "\n#define MODE_INIT\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE_AUX, "\n#define MODE_VALIDATE\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(FINALIZE_AUX, "\n#define MODE_FINALIZE\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_NO_MOTION_AUX, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE_NO_MOTION_AUX, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(FINALIZE_NO_MOTION_AUX, "\n#define MODE_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_INSTANCE64, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE_INSTANCE64, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_INSTANCE64_AUX, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(VALIDATE_INSTANCE64_AUX, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_INSTANCE64_EMPTY, "\n#define MODE_INIT\n#define MODE_EMPTY\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE, "\n#define MODE_INIT_FINALIZE\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_EMPTY, "\n#define MODE_INIT_FINALIZE\n#define MODE_EMPTY\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_NO_MOTION, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_AUX, "\n#define MODE_INIT_FINALIZE\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_NO_MOTION_AUX, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_INSTANCE64, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_INSTANCE64_AUX, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false));
		modes.push_back(ShaderRD::VariantDefine(INIT_FINALIZE_INSTANCE64_EMPTY, "\n#define MODE_INIT_FINALIZE\n#define MODE_EMPTY\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false));
		shader = memnew(ParticlesExternalGuardShaderRD);
		shader->set_synchronous_compilation(true);
		shader->initialize(modes, "\n#define EXTERNAL_MAX_SURFACES " + uitos(ExternalOutputConfig::MAX_FLATTENED_SURFACES) + "u\n");
		initialized = true;
	}
	supports_fused =
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET) >= FUSED_STAGE_STORAGE_BUFFERS &&
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE) >= FUSED_STAGE_STORAGE_BUFFERS;
	for (int i = 0; i < MODE_COUNT; i++) {
		mode_failed[i] = false;
		pipelines[i] = RID();
		if (is_fused_mode(Mode(i))) {
			shader->set_variant_enabled(i, supports_fused);
		}
	}
	shader_version = shader->version_create();
	if (shader_version.is_null()) {
		supports_fused = false;
		return ERR_CANT_CREATE;
	}
	ready = true;
	return OK;
}

Error ParticlesExternalGuard::prepare_mode(Mode p_mode) {
	if (p_mode < INIT || p_mode >= MODE_COUNT) {
		return ERR_INVALID_PARAMETER;
	}
	if (!ready || _require_main_render_thread() != OK) {
		return ERR_UNAVAILABLE;
	}
	if (is_fused_mode(p_mode) && !supports_fused) {
		return ERR_UNAVAILABLE;
	}
	if (pipelines[p_mode].is_valid()) {
		return OK;
	}
	if (mode_failed[p_mode]) {
		return ERR_CANT_CREATE;
	}
	RD *rd = RD::get_singleton();
	if (!rd || !shader || shader_version.is_null()) {
		return ERR_UNAVAILABLE;
	}
	if (!shader->is_group_enabled(p_mode)) {
		shader->enable_group(p_mode);
	}
	const RID variant = shader->version_get_shader(shader_version, p_mode);
	if (variant.is_null() || !shader->version_is_valid(shader_version)) {
		if (!shader->version_is_valid(shader_version)) {
			// ShaderRD invalidated and freed all variants on this version (cascade-freeing
			// dependent compute pipelines); tear down the guard prefix to avoid dangling RIDs.
			(void)_clear_pipeline_prefix();
		} else {
			mode_failed[p_mode] = true;
		}
		return ERR_CANT_CREATE;
	}
	const RID pipe = rd->compute_pipeline_create(variant);
	if (pipe.is_null() || !rd->compute_pipeline_is_valid(pipe)) {
		if (pipe.is_valid()) {
			rd->free_rid(pipe);
		}
		mode_failed[p_mode] = true;
		return ERR_CANT_CREATE;
	}
	pipelines[p_mode] = pipe;
	return OK;
}

Error ParticlesExternalGuard::_release_pipelines_impl() {
	const Error cleanup = _clear_pipeline_prefix();
	if (cleanup == OK && shader) {
		memdelete(shader);
		shader = nullptr;
		initialized = false;
	}
	return cleanup;
}

Error ParticlesExternalGuard::prepare_pipelines() {
	if (_require_main_render_thread() != OK) {
		return ERR_UNAVAILABLE;
	}
	return _prepare_pipelines_impl();
}

#ifdef TESTS_ENABLED
Error ParticlesExternalGuard::prepare_pipelines_standalone_rd() {
	if (RD::get_singleton() == nullptr) {
		return ERR_UNAVAILABLE;
	}
	standalone_rd_test_owner = true;
	const Error err = _prepare_pipelines_impl();
	if (err != OK) {
		standalone_rd_test_owner = false;
	}
	return err;
}

Error ParticlesExternalGuard::release_pipelines_standalone_rd() {
	if (!standalone_rd_test_owner || RD::get_singleton() == nullptr) {
		return ERR_UNAVAILABLE;
	}
	const Error cleanup = _release_pipelines_impl();
	standalone_rd_test_owner = false;
	return cleanup;
}
#endif

RID ParticlesExternalGuard::get_pipeline(Mode p_mode) const {
	if (!ready || p_mode < INIT || p_mode >= MODE_COUNT || _require_main_render_thread() != OK) {
		return RID();
	}
	return pipelines[p_mode];
}

RID ParticlesExternalGuard::get_shader(Mode p_mode) {
	if (prepare_mode(p_mode) != OK) {
		return RID();
	}
	return shader->version_get_shader(shader_version, p_mode);
}

Error ParticlesExternalGuard::release_pipelines() {
	if (_require_main_render_thread() != OK) {
		return ERR_UNAVAILABLE;
	}
	return _release_pipelines_impl();
}

Error ParticlesExternalGuard::configure_multi_mesh_proof(GeometryProofHeader &r_proof, uint32_t p_mesh_count) {
	if (p_mesh_count > MAX_MESH_VARIANTS) {
		return ERR_INVALID_PARAMETER;
	}
	r_proof.options[2] = p_mesh_count > 1u ? p_mesh_count : 0u;
	return OK;
}

Error ParticlesExternalGuard::configure_surface_mesh_index(SurfaceProof &r_surface, const GeometryProofHeader &p_proof, uint32_t p_mesh_index) {
	const uint32_t mesh_variant_count = p_proof.options[2];
	if (mesh_variant_count == 0u) {
		if (p_mesh_index != 0u) {
			return ERR_INVALID_PARAMETER;
		}
		r_surface.command[2] = 0u;
		return OK;
	}
	if (mesh_variant_count < 2u || mesh_variant_count > MAX_MESH_VARIANTS || p_mesh_index >= mesh_variant_count) {
		return ERR_INVALID_PARAMETER;
	}
	r_surface.command[2] = p_mesh_index;
	return OK;
}

Error ParticlesExternalGuard::plan_layout(const PushConstant &p_request, const Bindings &p_bindings, const GeometryProofHeader &p_proof, uint32_t p_max_groups_x, LayoutPlan &r_plan, bool p_instance64) {
	if (p_request.capacity > (1u << 20) || p_request.surface_count == 0 || p_request.surface_count > ExternalOutputConfig::MAX_FLATTENED_SURFACES ||
			p_request.record_base != 0 || p_request.record_count != p_request.capacity || p_request.reserved0 != 0 || p_request.reserved1 != 0 || p_max_groups_x == 0) {
		return ERR_INVALID_PARAMETER;
	}
	const uint32_t mesh_variant_count = p_proof.options[2];
	if (p_proof.options[0] > 1 || p_proof.options[1] > 1 || (p_request.capacity == 0 && p_proof.options[1] != 0) ||
			(mesh_variant_count != 0 && (mesh_variant_count < 2 || mesh_variant_count > MAX_MESH_VARIANTS || p_request.surface_count < mesh_variant_count)) ||
			(p_proof.options[3] & ~1u) != 0) {
		return ERR_INVALID_PARAMETER;
	}
	if (p_instance64 && (p_proof.options[0] != 0 || mesh_variant_count != 0 || p_bindings.buffers[PREVIOUS_RECORDS].rid.is_valid() || p_bindings.buffers[PREVIOUS_RECORDS].byte_length != 0)) {
		return ERR_INVALID_PARAMETER;
	}
	const uint64_t record_stride = p_instance64 ? 64u : 192u;
	const uint64_t records_bytes = uint64_t(p_request.capacity) * record_stride;
	const bool no_previous_records = p_request.capacity != 0 && (p_instance64 || (p_proof.options[0] == 0 && p_bindings.buffers[PREVIOUS_RECORDS].rid.is_null() && p_bindings.buffers[PREVIOUS_RECORDS].byte_length == 0));
	const uint64_t previous_bytes = no_previous_records ? 0 : records_bytes;
	const bool aux_enabled = p_request.capacity != 0 && p_proof.options[1] == 1;
	const uint64_t aux_bytes = aux_enabled ? uint64_t(p_request.capacity) * 32 : 0;
	const uint64_t expected[BINDING_COUNT] = { records_bytes, previous_bytes, 32, 0, GUARD_SCRATCH_BYTES, 32, uint64_t(p_request.surface_count) * 20, 240 + uint64_t(p_request.surface_count) * 144, 0, 0, 0, 0, aux_bytes };
	auto is_source = [](uint32_t p_binding) { return p_binding == SOURCE_COUNT || (p_binding >= SOURCE_COUNT_VALIDITY && p_binding <= SOURCE_INSTANCE_GATE); };
	for (uint32_t i = 0; i < BINDING_COUNT; i++) {
		const BufferBinding &buffer = p_bindings.buffers[i];
		const bool valid_length = is_source(i)
				? buffer.byte_length >= 4
				: (i == GUARD_SCRATCH
								  ? (buffer.byte_length == GUARD_SCRATCH_BYTES || (mesh_variant_count == 0 && buffer.byte_length == LEGACY_GUARD_SCRATCH_BYTES))
								  : buffer.byte_length == expected[i]);
		if (buffer.byte_length > UINT32_MAX || (buffer.byte_length & 3) != 0 || !valid_length) {
			return ERR_INVALID_PARAMETER;
		}
		const bool absent_records = (p_request.capacity == 0 && (i == CURRENT_RECORDS || i == PREVIOUS_RECORDS)) ||
				(no_previous_records && i == PREVIOUS_RECORDS) ||
				(!aux_enabled && i == INSTANCE_AUX_PARAMS);
		if (absent_records ? buffer.rid.is_valid() : buffer.rid.is_null()) {
			return ERR_INVALID_PARAMETER;
		}
		// Only the five readonly source blocks may share an original backing.
		// Every other binding remains exclusive, including records/meta/proof.
		// Aliases across distinct RIDs still require the owner's allocation proof.
		for (uint32_t j = 0; j < i; j++) {
			if (buffer.rid.is_valid() && buffer.rid == p_bindings.buffers[j].rid &&
					(!is_source(i) || !is_source(j) || buffer.byte_length != p_bindings.buffers[j].byte_length)) {
				return ERR_INVALID_PARAMETER;
			}
		}
	}
	if (p_proof.source_accessor[0] >= p_bindings.buffers[SOURCE_COUNT].byte_length / 4 ||
			p_proof.source_accessor[1] != 0 || p_proof.source_accessor[2] != 0 ||
			(p_proof.source_accessor[3] != 1 && p_proof.source_accessor[3] != 2)) {
		return ERR_INVALID_PARAMETER;
	}
	for (uint32_t gate = 0; gate < 4; gate++) {
		if (p_proof.source_gate_words[gate] >= p_bindings.buffers[SOURCE_COUNT_VALIDITY + gate].byte_length / 4) {
			return ERR_INVALID_PARAMETER;
		}
	}
	LayoutPlan plan;
	if (p_instance64) {
		if (p_request.capacity == 0) {
			plan.initialize_mode = INIT_INSTANCE64_EMPTY;
			plan.finalize_mode = FINALIZE_EMPTY;
			plan.fused_init_finalize_mode = INIT_FINALIZE_INSTANCE64_EMPTY;
		} else {
			plan.initialize_mode = aux_enabled ? INIT_INSTANCE64_AUX : INIT_INSTANCE64;
			plan.validate_mode = aux_enabled ? VALIDATE_INSTANCE64_AUX : VALIDATE_INSTANCE64;
			plan.finalize_mode = aux_enabled ? FINALIZE_NO_MOTION_AUX : FINALIZE_NO_MOTION;
			plan.fused_init_finalize_mode = aux_enabled ? INIT_FINALIZE_INSTANCE64_AUX : INIT_FINALIZE_INSTANCE64;
		}
	} else if (p_request.capacity == 0) {
		// These variants omit record descriptors entirely. No zero-sized or
		// dummy particle buffer is required by their reflected layout.
		plan.initialize_mode = INIT_EMPTY;
		plan.finalize_mode = FINALIZE_EMPTY;
		plan.fused_init_finalize_mode = INIT_FINALIZE_EMPTY;
	} else if (no_previous_records) {
		plan.initialize_mode = aux_enabled ? INIT_NO_MOTION_AUX : INIT_NO_MOTION;
		plan.validate_mode = aux_enabled ? VALIDATE_NO_MOTION_AUX : VALIDATE_NO_MOTION;
		plan.finalize_mode = aux_enabled ? FINALIZE_NO_MOTION_AUX : FINALIZE_NO_MOTION;
		plan.fused_init_finalize_mode = aux_enabled ? INIT_FINALIZE_NO_MOTION_AUX : INIT_FINALIZE_NO_MOTION;
	} else if (aux_enabled) {
		plan.initialize_mode = INIT_AUX;
		plan.validate_mode = VALIDATE_AUX;
		plan.finalize_mode = FINALIZE_AUX;
		plan.fused_init_finalize_mode = INIT_FINALIZE_AUX;
	}
	plan.initialize = p_request;
	plan.initialize.record_count = 0;
	plan.finalize = plan.initialize;
	// Each mode needs its own closed dispatch with an intervening compute
	// barrier. No aggregate status may be finalized inside validation dispatch.
	// Group limits bound lanes, not work credit: each lane checks every actual
	// flattened surface (and its eight corners). The original owner must admit
	// that capacity * surface_count work before recording these chunks.
	const uint64_t chunk_capacity = MIN(uint64_t(p_max_groups_x) * 64, uint64_t(p_request.capacity));
	for (uint32_t base = 0; base < p_request.capacity;) {
		PushConstant chunk = p_request;
		chunk.record_base = base;
		chunk.record_count = uint32_t(MIN(chunk_capacity, uint64_t(p_request.capacity - base)));
		plan.validation_chunks.push_back(chunk);
		plan.validation_groups_x.push_back((chunk.record_count + 63) / 64);
		base += chunk.record_count;
	}
	auto push_uniform = [&](Vector<RD::Uniform> &r_list, Binding p_binding) {
		if (p_bindings.buffers[p_binding].rid.is_valid()) {
			r_list.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, p_binding, p_bindings.buffers[p_binding].rid));
		}
	};
	// Mode-scoped descriptor lists keep every stage within Vulkan 1.1's baseline <= 8 SSBOs.
	const Binding init_bindings[] = {
		OUTPUT_META,
		SOURCE_COUNT,
		GUARD_SCRATCH,
		GEOMETRY_PROOF,
		SOURCE_COUNT_VALIDITY,
		SOURCE_ATTRIBUTES_VALIDITY,
		SOURCE_DENSE_IDS_VALIDITY,
		SOURCE_INSTANCE_GATE,
	};
	for (Binding b : init_bindings) {
		push_uniform(plan.init_uniforms, b);
	}
	if (p_request.capacity > 0) {
		push_uniform(plan.validate_uniforms, CURRENT_RECORDS);
		if (!no_previous_records) {
			push_uniform(plan.validate_uniforms, PREVIOUS_RECORDS);
		}
		push_uniform(plan.validate_uniforms, GUARD_SCRATCH);
		push_uniform(plan.validate_uniforms, GEOMETRY_PROOF);
		if (aux_enabled) {
			push_uniform(plan.validate_uniforms, INSTANCE_AUX_PARAMS);
		}
	}
	const Binding finalize_bindings[] = {
		GUARD_SCRATCH,
		GUARD_STATUS,
		PROTECTED_COMMANDS,
		GEOMETRY_PROOF,
	};
	for (Binding b : finalize_bindings) {
		push_uniform(plan.finalize_uniforms, b);
	}
	const Binding fused_bindings[] = {
		OUTPUT_META,
		SOURCE_COUNT,
		GUARD_SCRATCH,
		GUARD_STATUS,
		PROTECTED_COMMANDS,
		GEOMETRY_PROOF,
		SOURCE_COUNT_VALIDITY,
		SOURCE_ATTRIBUTES_VALIDITY,
		SOURCE_DENSE_IDS_VALIDITY,
		SOURCE_INSTANCE_GATE,
	};
	for (Binding b : fused_bindings) {
		push_uniform(plan.fused_init_finalize_uniforms, b);
	}
	r_plan = plan;
	return OK;
}

} // namespace RendererRD
