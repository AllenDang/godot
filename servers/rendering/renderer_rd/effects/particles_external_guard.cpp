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

#include "servers/rendering/renderer_rd/deferred_shader_warmup.h"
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

Vector<ShaderRD::VariantDefine> ParticlesExternalGuard::build_variant_defines() {
	Vector<ShaderRD::VariantDefine> defines;
	defines.resize(MODE_COUNT);
	// Group 0 (startup warmup): INIT, FINALIZE (2 variants).
	// Group 1 (startup warmup): Fused MODE_INIT_FINALIZE (1 variant).
	// Groups 2..7 (lazy on-demand): 6 MODE_VALIDATE* layouts compiled ONLY when validation is actually requested.
	// All groups start disabled (default_enabled = false) so cold startup does zero compilation.
	defines.write[INIT] = ShaderRD::VariantDefine(0, "\n#define MODE_INIT\n", false);
	defines.write[FINALIZE] = ShaderRD::VariantDefine(0, "\n#define MODE_FINALIZE\n", false);
	defines.write[INIT_FINALIZE] = ShaderRD::VariantDefine(FUSED_GROUP_INDEX, "\n#define MODE_INIT_FINALIZE\n", false);
	defines.write[VALIDATE] = ShaderRD::VariantDefine(group_for_mode(VALIDATE), "\n#define MODE_VALIDATE\n", false);
	defines.write[VALIDATE_NO_MOTION] = ShaderRD::VariantDefine(group_for_mode(VALIDATE_NO_MOTION), "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n", false);
	defines.write[VALIDATE_AUX] = ShaderRD::VariantDefine(group_for_mode(VALIDATE_AUX), "\n#define MODE_VALIDATE\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[VALIDATE_NO_MOTION_AUX] = ShaderRD::VariantDefine(group_for_mode(VALIDATE_NO_MOTION_AUX), "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[VALIDATE_INSTANCE64] = ShaderRD::VariantDefine(group_for_mode(VALIDATE_INSTANCE64), "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[VALIDATE_INSTANCE64_AUX] = ShaderRD::VariantDefine(group_for_mode(VALIDATE_INSTANCE64_AUX), "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false);
	return defines;
}

void ParticlesExternalGuard::_pipeline_create_group_elem(void *p_userdata, uint32_t p_index) {
	AsyncPipelineJob *job = static_cast<AsyncPipelineJob *>(p_userdata);
	if (p_index < job->shader_variants.size()) {
		const int mode_idx = job->shader_variants[p_index].first;
		const RID variant = job->shader_variants[p_index].second;
		if (job->cancel_flag != nullptr && job->cancel_flag->load(std::memory_order_acquire)) {
			int expected = int(OK);
			job->error.compare_exchange_strong(expected, int(ERR_BUSY), std::memory_order_acq_rel);
		} else if (variant.is_null()) {
			int expected = int(OK);
			job->error.compare_exchange_strong(expected, int(ERR_CANT_CREATE), std::memory_order_acq_rel);
		} else {
			const RID pipe = job->rd->compute_pipeline_create(variant);
			if (pipe.is_null()) {
				int expected = int(OK);
				job->error.compare_exchange_strong(expected, int(ERR_CANT_CREATE), std::memory_order_acq_rel);
			} else {
				job->created_pipelines[p_index] = { mode_idx, pipe };
			}
		}
	}
	if (job->remaining.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
		job->finished.store(true, std::memory_order_release);
	}
}

void ParticlesExternalGuard::_update_progress_atomics() {
	uint32_t done_count = 0;
	for (uint32_t g = 0; g < GROUP_COUNT; ++g) {
		if ((completed_group_mask & (1u << g)) != 0u) {
			++done_count;
		}
	}
	completed_groups_atomic.store(done_count, std::memory_order_release);
	const Error term = static_cast<Error>(terminal_error_atomic.load(std::memory_order_acquire));
	terminal_done_atomic.store(ready || (term != ERR_UNCONFIGURED && term != OK), std::memory_order_release);
}

void ParticlesExternalGuard::_mark_terminal_error(Error p_err) {
	terminal_error_atomic.store(int(p_err), std::memory_order_release);
	terminal_done_atomic.store(true, std::memory_order_release);
}

void ParticlesExternalGuard::request_cancel_and_wait_async() {
	cancel_requested.store(true, std::memory_order_release);

	WorkerThreadPool::GroupID group_to_wait = WorkerThreadPool::INVALID_TASK_ID;
	AsyncPipelineJob *job_to_free = nullptr;
	int compiling_group = -1;
	ParticlesExternalGuardShaderRD *compiling_shader = nullptr;
	RID compiling_version;

	{
		MutexLock lock(async_state_mutex);
		if (active_phase == GroupPhase::PIPELINE_CREATING) {
			group_to_wait = active_pipeline_group;
			active_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
			job_to_free = active_pipeline_job;
			active_pipeline_job = nullptr;
		} else if (active_phase == GroupPhase::SHADER_COMPILING) {
			compiling_group = active_group;
			compiling_shader = shader;
			compiling_version = shader_version;
		}
		active_group = -1;
		active_phase = GroupPhase::NONE;
	}

	if (group_to_wait != WorkerThreadPool::INVALID_TASK_ID) {
		if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
			wtp->wait_for_group_task_completion(group_to_wait);
		}
	}
	if (job_to_free != nullptr) {
		if (RD *rd = RD::get_singleton()) {
			for (uint32_t i = 0; i < job_to_free->created_pipelines.size(); ++i) {
				const RID pipe = job_to_free->created_pipelines[i].second;
				if (pipe.is_valid() && rd->compute_pipeline_is_valid(pipe)) {
					rd->free_rid(pipe);
				}
			}
		}
		memdelete(job_to_free);
	}
	WorkerThreadPool::GroupID prewarm_group_to_wait = WorkerThreadPool::INVALID_TASK_ID;
	AsyncPipelineJob *prewarm_job_to_free = nullptr;
	int prewarm_compiling_group = -1;
	ParticlesExternalGuardShaderRD *prewarm_compiling_shader = nullptr;
	RID prewarm_compiling_version;
	{
		MutexLock lock(validate_prewarm_mutex);
		if (prewarm_active_phase == GroupPhase::PIPELINE_CREATING) {
			prewarm_group_to_wait = prewarm_pipeline_group;
			prewarm_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
			prewarm_job_to_free = prewarm_pipeline_job;
			prewarm_pipeline_job = nullptr;
		} else if (prewarm_active_phase == GroupPhase::SHADER_COMPILING) {
			prewarm_compiling_group = prewarm_active_group;
			prewarm_compiling_shader = shader;
			prewarm_compiling_version = shader_version;
		}
		prewarm_active_group = -1;
		prewarm_active_mode = -1;
		prewarm_active_phase = GroupPhase::NONE;
	}

	if (prewarm_group_to_wait != WorkerThreadPool::INVALID_TASK_ID) {
		if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
			wtp->wait_for_group_task_completion(prewarm_group_to_wait);
		}
	}
	if (prewarm_job_to_free != nullptr) {
		if (RD *rd = RD::get_singleton()) {
			for (uint32_t i = 0; i < prewarm_job_to_free->created_pipelines.size(); ++i) {
				const RID pipe = prewarm_job_to_free->created_pipelines[i].second;
				if (pipe.is_valid() && rd->compute_pipeline_is_valid(pipe)) {
					rd->free_rid(pipe);
				}
			}
		}
		memdelete(prewarm_job_to_free);
	}
	if (prewarm_compiling_group >= 0 && prewarm_compiling_shader != nullptr && prewarm_compiling_version.is_valid()) {
		(void)prewarm_compiling_shader->version_finish_group_compile_optional(prewarm_compiling_version, prewarm_compiling_group, true);
	}

	if (compiling_group >= 0 && compiling_shader != nullptr && compiling_version.is_valid()) {
		(void)compiling_shader->version_finish_group_compile(compiling_version, compiling_group);
	}
}

bool ParticlesExternalGuard::is_validate_prewarm_bg_idle() const {
	MutexLock lock(validate_prewarm_mutex);
	if (prewarm_group_starting) {
		return false;
	}
	if (prewarm_active_phase == GroupPhase::PIPELINE_CREATING) {
		return prewarm_pipeline_job == nullptr || prewarm_pipeline_job->finished.load(std::memory_order_acquire);
	}
	if (prewarm_active_phase == GroupPhase::SHADER_COMPILING && prewarm_active_group >= 0 && shader != nullptr && shader_version.is_valid()) {
		return shader->version_is_group_compile_done(shader_version, prewarm_active_group);
	}
	return true;
}

uint32_t ParticlesExternalGuard::get_prewarm_completed_validate_mask() const {
	MutexLock lock(validate_prewarm_mutex);
	return prewarm_completed_mask;
}

bool ParticlesExternalGuard::is_bg_idle() const {
	{
		MutexLock lock(async_state_mutex);
		if (group_compile_starting) {
			return false;
		}
		if (active_phase == GroupPhase::PIPELINE_CREATING) {
			if (!(active_pipeline_job == nullptr || active_pipeline_job->finished.load(std::memory_order_acquire))) {
				return false;
			}
		} else if (active_phase == GroupPhase::SHADER_COMPILING && active_group >= 0 && shader != nullptr && shader_version.is_valid()) {
			if (!shader->version_is_group_compile_done(shader_version, active_group)) {
				return false;
			}
		}
	}
	return is_validate_prewarm_bg_idle();
}

void ParticlesExternalGuard::get_async_progress(uint32_t &r_completed_groups, uint32_t &r_total_groups, bool &r_done) const {
	r_completed_groups = completed_groups_atomic.load(std::memory_order_acquire);
	r_total_groups = GROUP_COUNT;
	r_done = terminal_done_atomic.load(std::memory_order_acquire);
}

Error ParticlesExternalGuard::_clear_pipeline_prefix() {
	ready = false;
	completed_group_mask = 0;
	{
		MutexLock lock(validate_prewarm_mutex);
		prewarm_completed_mask = 0u;
		prewarm_active_group = -1;
		prewarm_active_mode = -1;
		prewarm_active_phase = GroupPhase::NONE;
	}
	{
		MutexLock lock(lazy_validate_mutex);
		lazy_validate_failed_mask = 0u;
	}
	{
		MutexLock lock(async_state_mutex);
		active_group = -1;
		active_phase = GroupPhase::NONE;
	}
	RD *rd = RD::get_singleton();
	for (int i = MODE_COUNT - 1; i >= 0; i--) {
		if (pipelines[i].is_valid()) {
			if (rd && rd->compute_pipeline_is_valid(pipelines[i])) {
				rd->free_rid(pipelines[i]);
			}
			pipelines[i] = RID();
		}
	}
	RID version_to_free;
	{
		MutexLock lock(async_state_mutex);
		version_to_free = shader_version;
		shader_version = RID();
	}
	if (version_to_free.is_valid()) {
		if (!shader->version_free(version_to_free)) {
			return ERR_BUG;
		}
	}
	_update_progress_atomics();
	return OK;
}

ParticlesExternalGuard::~ParticlesExternalGuard() {
	if (shader || active_pipeline_group != WorkerThreadPool::INVALID_TASK_ID || active_pipeline_job != nullptr ||
			prewarm_pipeline_group != WorkerThreadPool::INVALID_TASK_ID || prewarm_pipeline_job != nullptr) {
		// No scheduler or completion guess is introduced here. A wrong-thread
		// destruction is an owner bug; retain native objects rather than free them
		// off-thread via ShaderRD's destructor. The owner must release on main RT.
		ERR_FAIL_COND_MSG(_require_main_render_thread() != OK, "External guard pipelines must be retired and destroyed by their main-RD owner on the render thread.");
		request_cancel_and_wait_async();
		ERR_FAIL_COND_MSG(_clear_pipeline_prefix() != OK, "External guard shader version could not be released.");
		if (shader) {
			MutexLock lock(async_state_mutex);
			ParticlesExternalGuardShaderRD *to_delete = shader;
			shader = nullptr;
			memdelete(to_delete);
		}
	}
}

Error ParticlesExternalGuard::_initialize_shader_shell_impl() {
	if (ready) {
		return OK;
	}
	const Error term = get_terminal_error();
	if (term != ERR_UNCONFIGURED && term != OK) {
		return term;
	}
	RD *rd = RD::get_singleton();
	if (!rd ||
			rd->limit_get(RD::LIMIT_MAX_PUSH_CONSTANT_SIZE) < sizeof(PushConstant) ||
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET) < MAX_STAGE_STORAGE_BUFFERS ||
			rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE) < MAX_STAGE_STORAGE_BUFFERS ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X) < 64 ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS) < 64 ||
			rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X) == 0) {
		_mark_terminal_error(ERR_UNAVAILABLE);
		return ERR_UNAVAILABLE;
	}
	if (!initialized) {
		ParticlesExternalGuardShaderRD *new_shader = memnew(ParticlesExternalGuardShaderRD);
		new_shader->initialize(build_variant_defines(), "\n#define EXTERNAL_MAX_SURFACES " + uitos(ExternalOutputConfig::MAX_FLATTENED_SURFACES) + "u\n");
		supports_fused =
				rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET) >= FUSED_STAGE_STORAGE_BUFFERS &&
				rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE) >= FUSED_STAGE_STORAGE_BUFFERS;
		for (int i = 0; i < MODE_COUNT; i++) {
			if (is_fused_mode(Mode(i))) {
				new_shader->set_variant_enabled(i, supports_fused);
			}
		}
		{
			MutexLock lock(async_state_mutex);
			shader = new_shader;
		}
		initialized = true;
	}
	if (shader_version.is_null()) {
		RID new_version = shader->version_create();
		if (new_version.is_null()) {
			_mark_terminal_error(ERR_CANT_CREATE);
			return ERR_CANT_CREATE;
		}
		MutexLock lock(async_state_mutex);
		shader_version = new_version;
	}
	return OK;
}

Error ParticlesExternalGuard::initialize_shader_shell() {
	if (_require_main_render_thread() != OK) {
		return ERR_UNAVAILABLE;
	}
	return _initialize_shader_shell_impl();
}

bool ParticlesExternalGuard::_kick_pipeline_create_for_active_group() {
	RD *rd = RD::get_singleton();
	WorkerThreadPool *wtp = WorkerThreadPool::get_singleton();
	if (!rd || !wtp || !shader || shader_version.is_null() || active_group < 0) {
		return false;
	}
	AsyncPipelineJob *job = memnew(AsyncPipelineJob);
	job->rd = rd;
	job->cancel_flag = &cancel_requested;
	const LocalVector<int> &group_variants = shader->get_group_to_variants(active_group);
	for (uint32_t i = 0; i < group_variants.size(); ++i) {
		const int mode_idx = group_variants[i];
		if (!shader->is_variant_enabled(mode_idx)) {
			continue;
		}
		const RID variant = shader->version_get_shader(shader_version, mode_idx);
		if (variant.is_null()) {
			memdelete(job);
			return false;
		}
		job->shader_variants.push_back({ mode_idx, variant });
	}
	const uint32_t variant_count = job->shader_variants.size();
	job->created_pipelines.resize(variant_count);
	for (uint32_t i = 0; i < variant_count; ++i) {
		job->created_pipelines[i] = { job->shader_variants[i].first, RID() };
	}
	if (variant_count == 0u) {
		job->finished.store(true, std::memory_order_release);
		MutexLock lock(async_state_mutex);
		active_pipeline_job = job;
		active_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
		active_phase = GroupPhase::PIPELINE_CREATING;
		return true;
	}
	const int worker_count = int(MIN(4u, variant_count));
	job->remaining.store(variant_count, std::memory_order_release);
	{
		MutexLock lock(async_state_mutex);
		active_pipeline_job = job;
		active_phase = GroupPhase::PIPELINE_CREATING;
		active_pipeline_group = wtp->add_native_group_task(&_pipeline_create_group_elem, job, int(variant_count), worker_count, false, "ExternalGuardPipelineCreate");
	}
	return true;
}

Error ParticlesExternalGuard::_create_group_pipelines_sync(int p_group) {
	RD *rd = RD::get_singleton();
	if (!rd || !shader || shader_version.is_null() || !shader->version_is_valid(shader_version)) {
		return ERR_UNAVAILABLE;
	}
	RenderingDeviceDriver::ScopedScudoPurgeDefer scudo_defer;
	const LocalVector<int> &group_variants = shader->get_group_to_variants(p_group);
	LocalVector<int> mode_indices;
	LocalVector<RID> shader_rids;
	for (uint32_t i = 0; i < group_variants.size(); ++i) {
		const int mode_idx = group_variants[i];
		if (!shader->is_variant_enabled(mode_idx)) {
			pipelines[mode_idx] = RID();
			continue;
		}
		const RID variant = shader->version_get_shader(shader_version, mode_idx);
		if (variant.is_null()) {
			return ERR_CANT_CREATE;
		}
		mode_indices.push_back(mode_idx);
		shader_rids.push_back(variant);
	}
	const uint32_t variant_count = shader_rids.size();
	if (variant_count == 0u) {
		completed_group_mask |= (1u << p_group);
		_update_progress_atomics();
		return OK;
	}
	Vector<RID> created_pipes;
	const Error err = rd->compute_pipelines_create_batch(VectorView<RID>(shader_rids.ptr(), variant_count), created_pipes);
	if (err != OK || uint32_t(created_pipes.size()) != variant_count) {
		return err != OK ? err : ERR_CANT_CREATE;
	}
	for (uint32_t i = 0; i < variant_count; ++i) {
		const RID pipe = created_pipes[i];
		if (pipe.is_null() || !rd->compute_pipeline_is_valid(pipe)) {
			for (uint32_t j = 0; j < variant_count; ++j) {
				if (created_pipes[j].is_valid() && rd->compute_pipeline_is_valid(created_pipes[j])) {
					rd->free_rid(created_pipes[j]);
				}
			}
			return ERR_CANT_CREATE;
		}
	}
	for (uint32_t i = 0; i < variant_count; ++i) {
		pipelines[mode_indices[i]] = created_pipes[i];
	}
	completed_group_mask |= (1u << p_group);
	_update_progress_atomics();
	return OK;
}

Error ParticlesExternalGuard::_adopt_or_sync_active_group(bool p_blocking) {
	if (active_phase == GroupPhase::PIPELINE_CREATING) {
		if (!p_blocking && (active_pipeline_job == nullptr || !active_pipeline_job->finished.load(std::memory_order_acquire))) {
			return ERR_BUSY;
		}
		WorkerThreadPool::GroupID group_id = WorkerThreadPool::INVALID_TASK_ID;
		AsyncPipelineJob *job = nullptr;
		const int finished_group = active_group;
		{
			MutexLock lock(async_state_mutex);
			group_id = active_pipeline_group;
			active_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
			job = active_pipeline_job;
			active_pipeline_job = nullptr;
			active_group = -1;
			active_phase = GroupPhase::NONE;
		}
		if (group_id != WorkerThreadPool::INVALID_TASK_ID) {
			if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
				wtp->wait_for_group_task_completion(group_id);
			}
		}
		if (job == nullptr) {
			return ERR_BUG;
		}
		RD *rd = RD::get_singleton();
		Error job_err = static_cast<Error>(job->error.load(std::memory_order_acquire));
		if (job_err == OK) {
			for (uint32_t i = 0; i < job->created_pipelines.size(); ++i) {
				const RID pipe = job->created_pipelines[i].second;
				if (pipe.is_null() || !rd || !rd->compute_pipeline_is_valid(pipe)) {
					job_err = ERR_CANT_CREATE;
					break;
				}
			}
		}
		if (job_err != OK) {
			if (rd) {
				for (uint32_t i = 0; i < job->created_pipelines.size(); ++i) {
					const RID pipe = job->created_pipelines[i].second;
					if (pipe.is_valid() && rd->compute_pipeline_is_valid(pipe)) {
						rd->free_rid(pipe);
					}
				}
			}
			memdelete(job);
			return job_err;
		}
		for (uint32_t i = 0; i < job->created_pipelines.size(); ++i) {
			pipelines[job->created_pipelines[i].first] = job->created_pipelines[i].second;
		}
		memdelete(job);
		completed_group_mask |= (1u << finished_group);
		_update_progress_atomics();
		return OK;
	}
	if (active_phase == GroupPhase::SHADER_COMPILING) {
		if (!p_blocking && !shader->version_is_group_compile_done(shader_version, active_group)) {
			return ERR_BUSY;
		}
		const int grp = active_group;
		if (!shader->version_finish_group_compile(shader_version, grp)) {
			MutexLock lock(async_state_mutex);
			active_group = -1;
			active_phase = GroupPhase::NONE;
			return ERR_CANT_CREATE;
		}
		if (p_blocking) {
			{
				MutexLock lock(async_state_mutex);
				active_group = -1;
				active_phase = GroupPhase::NONE;
			}
			return _create_group_pipelines_sync(grp);
		}
		{
			MutexLock lock(async_state_mutex);
			active_phase = GroupPhase::SHADER_DONE_AWAITING_PIPELINE;
		}
		return OK;
	}
	if (active_phase == GroupPhase::SHADER_DONE_AWAITING_PIPELINE && p_blocking) {
		const int grp = active_group;
		{
			MutexLock lock(async_state_mutex);
			active_group = -1;
			active_phase = GroupPhase::NONE;
		}
		return _create_group_pipelines_sync(grp);
	}
	return OK;
}

ParticlesExternalGuard::Mode ParticlesExternalGuard::_pick_next_validate_prewarm_mode(uint32_t p_requested_mask, uint32_t p_completed_mask, uint32_t p_failed_mask) {
	const uint32_t done_or_failed = p_completed_mask | p_failed_mask;
	// Requested-only: never speculatively compile unrequested MODE_VALIDATE* variants post-ready on mobile.
	const uint32_t candidates = p_requested_mask & ALL_VALIDATE_MODES_MASK & ~done_or_failed;
	for (uint32_t m = 0; m < uint32_t(MODE_COUNT); ++m) {
		if ((candidates & (1u << m)) != 0u && is_validate_mode(static_cast<Mode>(m))) {
			return static_cast<Mode>(m);
		}
	}
	return MODE_COUNT;
}

void ParticlesExternalGuard::request_validate_prewarm(uint32_t p_mode_mask) const {
	const uint32_t filtered = p_mode_mask & ALL_VALIDATE_MODES_MASK;
	if (filtered == 0u) {
		return;
	}
	bool should_kick = false;
	{
		MutexLock lock(validate_prewarm_mutex);
		prewarm_requested_mask |= filtered;
		should_kick = ready && (filtered & ~prewarm_completed_mask) != 0u;
	}
	if (should_kick) {
		if (std::shared_ptr<DeferredShaderWarmup> warmup = DeferredShaderWarmup::acquire_singleton()) {
			warmup->mark_high_priority_pending();
		}
	}
}

bool ParticlesExternalGuard::has_pending_validate_prewarm() const {
	if (!ready) {
		return false;
	}
	uint32_t failed_mask = 0u;
	uint32_t already_warm_mask = 0u;
	{
		MutexLock lock(lazy_validate_mutex);
		failed_mask = lazy_validate_failed_mask;
		for (uint32_t m = 0; m < uint32_t(MODE_COUNT); ++m) {
			if (is_validate_mode(static_cast<Mode>(m)) && pipelines[m].is_valid()) {
				already_warm_mask |= (1u << m);
			}
		}
	}
	MutexLock lock(validate_prewarm_mutex);
	if (prewarm_active_phase != GroupPhase::NONE || prewarm_group_starting) {
		return true;
	}
	return _pick_next_validate_prewarm_mode(prewarm_requested_mask, prewarm_completed_mask | already_warm_mask, failed_mask) != MODE_COUNT;
}

bool ParticlesExternalGuard::is_validate_mode_failed(Mode p_mode) const {
	if (!is_validate_mode(p_mode)) {
		return false;
	}
	MutexLock lock(lazy_validate_mutex);
	return (lazy_validate_failed_mask & (1u << uint32_t(p_mode))) != 0u;
}

bool ParticlesExternalGuard::_kick_prewarm_pipeline_create() {
	if (cancel_requested.load(std::memory_order_acquire) || !ready || !shader || shader_version.is_null()) {
		return false;
	}
	RD *rd = RD::get_singleton();
	if (!rd) {
		return false;
	}
	int mode_idx = -1;
	{
		MutexLock lock(validate_prewarm_mutex);
		mode_idx = prewarm_active_mode;
	}
	if (mode_idx < 0 || !is_validate_mode(static_cast<Mode>(mode_idx))) {
		return false;
	}
	const RID variant = shader->version_get_shader(shader_version, mode_idx);
	if (variant.is_null()) {
		return false;
	}
	AsyncPipelineJob *job = memnew(AsyncPipelineJob);
	job->rd = rd;
	job->cancel_flag = &cancel_requested;
	job->shader_variants.push_back({ mode_idx, variant });
	job->created_pipelines.resize(1);
	job->remaining.store(1u, std::memory_order_release);
	if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
		const WorkerThreadPool::GroupID gid = wtp->add_native_group_task(
				&ParticlesExternalGuard::_pipeline_create_group_elem,
				job,
				1,
				-1,
				false,
				"ParticlesExternalGuardValidatePSO");
		MutexLock lock(validate_prewarm_mutex);
		prewarm_pipeline_job = job;
		prewarm_pipeline_group = gid;
		prewarm_active_phase = GroupPhase::PIPELINE_CREATING;
		return true;
	}
	_pipeline_create_group_elem(job, 0);
	MutexLock lock(validate_prewarm_mutex);
	prewarm_pipeline_job = job;
	prewarm_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
	prewarm_active_phase = GroupPhase::PIPELINE_CREATING;
	return true;
}

Error ParticlesExternalGuard::_adopt_or_sync_prewarm_group(bool p_blocking) {
	GroupPhase phase = GroupPhase::NONE;
	int grp = -1;
	int mode_idx = -1;
	{
		MutexLock lock(validate_prewarm_mutex);
		phase = prewarm_active_phase;
		grp = prewarm_active_group;
		mode_idx = prewarm_active_mode;
	}
	if (phase == GroupPhase::PIPELINE_CREATING) {
		WorkerThreadPool::GroupID gid = WorkerThreadPool::INVALID_TASK_ID;
		AsyncPipelineJob *job = nullptr;
		{
			MutexLock lock(validate_prewarm_mutex);
			if (!p_blocking && (prewarm_pipeline_job == nullptr || !prewarm_pipeline_job->finished.load(std::memory_order_acquire))) {
				return ERR_BUSY;
			}
			gid = prewarm_pipeline_group;
			prewarm_pipeline_group = WorkerThreadPool::INVALID_TASK_ID;
			job = prewarm_pipeline_job;
			prewarm_pipeline_job = nullptr;
			prewarm_active_group = -1;
			prewarm_active_mode = -1;
			prewarm_active_phase = GroupPhase::NONE;
		}
		if (gid != WorkerThreadPool::INVALID_TASK_ID) {
			if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
				wtp->wait_for_group_task_completion(gid);
			}
		}
		if (job == nullptr) {
			return ERR_BUG;
		}
		RD *rd = RD::get_singleton();
		Error job_err = static_cast<Error>(job->error.load(std::memory_order_acquire));
		RID created_pipe;
		if (job_err == OK && !job->created_pipelines.is_empty()) {
			created_pipe = job->created_pipelines[0].second;
			if (created_pipe.is_null() || !rd || !rd->compute_pipeline_is_valid(created_pipe)) {
				job_err = ERR_CANT_CREATE;
			}
		}
		if (job_err != OK) {
			if (rd && created_pipe.is_valid() && rd->compute_pipeline_is_valid(created_pipe)) {
				rd->free_rid(created_pipe);
			}
			memdelete(job);
			if (mode_idx >= 0) {
				MutexLock lock(lazy_validate_mutex);
				lazy_validate_failed_mask |= (1u << uint32_t(mode_idx));
			}
			return job_err;
		}
		{
			MutexLock lock(lazy_validate_mutex);
			if (pipelines[mode_idx].is_null()) {
				pipelines[mode_idx] = created_pipe;
				lazy_validate_failed_mask &= ~(1u << uint32_t(mode_idx));
				created_pipe = RID();
			}
		}
		if (rd && created_pipe.is_valid() && rd->compute_pipeline_is_valid(created_pipe)) {
			rd->free_rid(created_pipe);
		}
		memdelete(job);
		{
			MutexLock lock(validate_prewarm_mutex);
			prewarm_completed_mask |= (1u << uint32_t(mode_idx));
		}
		return OK;
	}
	if (phase == GroupPhase::SHADER_COMPILING) {
		if (!p_blocking && !shader->version_is_group_compile_done(shader_version, grp)) {
			return ERR_BUSY;
		}
		if (!shader->version_finish_group_compile_optional(shader_version, grp, true)) {
			{
				MutexLock lock(validate_prewarm_mutex);
				prewarm_active_group = -1;
				prewarm_active_mode = -1;
				prewarm_active_phase = GroupPhase::NONE;
			}
			if (mode_idx >= 0) {
				MutexLock lock(lazy_validate_mutex);
				lazy_validate_failed_mask |= (1u << uint32_t(mode_idx));
			}
			return ERR_CANT_CREATE;
		}
		MutexLock lock(validate_prewarm_mutex);
		prewarm_active_phase = GroupPhase::SHADER_DONE_AWAITING_PIPELINE;
		return OK;
	}
	return OK;
}

ParticlesExternalGuard::AsyncStepStatus ParticlesExternalGuard::step_post_ready_validate_prewarm(bool p_paused) {
	if (!ready) {
		// Wait until startup GROUP_COUNT=2 warmup has completed.
		const Error term = get_terminal_error();
		if (term != ERR_UNCONFIGURED && term != OK) {
			return AsyncStepStatus::COMPLETED;
		}
		return AsyncStepStatus::IDLE;
	}
	if (cancel_requested.load(std::memory_order_acquire) || _require_main_render_thread() != OK || !shader || shader_version.is_null()) {
		return AsyncStepStatus::IDLE;
	}

	GroupPhase phase = GroupPhase::NONE;
	{
		MutexLock lock(validate_prewarm_mutex);
		phase = prewarm_active_phase;
	}
	if (phase == GroupPhase::PIPELINE_CREATING || phase == GroupPhase::SHADER_COMPILING) {
		const Error err = _adopt_or_sync_prewarm_group(false);
		if (err == ERR_BUSY) {
			return AsyncStepStatus::IN_PROGRESS;
		}
		if (cancel_requested.load(std::memory_order_acquire)) {
			return AsyncStepStatus::IDLE;
		}
		{
			MutexLock lock(validate_prewarm_mutex);
			phase = prewarm_active_phase;
		}
	}
	if (phase == GroupPhase::SHADER_DONE_AWAITING_PIPELINE) {
		if (p_paused || cancel_requested.load(std::memory_order_acquire)) {
			return AsyncStepStatus::IDLE;
		}
		if (!_kick_prewarm_pipeline_create()) {
			int failed_mode = -1;
			{
				MutexLock lock(validate_prewarm_mutex);
				failed_mode = prewarm_active_mode;
				prewarm_active_group = -1;
				prewarm_active_mode = -1;
				prewarm_active_phase = GroupPhase::NONE;
			}
			if (failed_mode >= 0) {
				MutexLock lock(lazy_validate_mutex);
				lazy_validate_failed_mask |= (1u << uint32_t(failed_mode));
			}
		}
		return AsyncStepStatus::IN_PROGRESS;
	}

	// Sync already-compiled lazy validate pipelines into prewarm_completed_mask.
	uint32_t already_warm_mask = 0u;
	uint32_t failed_mask = 0u;
	{
		MutexLock lock(lazy_validate_mutex);
		for (uint32_t m = 0; m < uint32_t(MODE_COUNT); ++m) {
			if (is_validate_mode(static_cast<Mode>(m)) && pipelines[m].is_valid()) {
				already_warm_mask |= (1u << m);
			}
		}
		failed_mask = lazy_validate_failed_mask;
	}
	uint32_t req_mask = 0u;
	uint32_t comp_mask = 0u;
	{
		MutexLock lock(validate_prewarm_mutex);
		prewarm_completed_mask |= already_warm_mask;
		req_mask = prewarm_requested_mask;
		comp_mask = prewarm_completed_mask;
	}

	const Mode next_mode = _pick_next_validate_prewarm_mode(req_mask, comp_mask, failed_mask);
	if (next_mode == MODE_COUNT) {
		return AsyncStepStatus::COMPLETED;
	}
	if (p_paused || cancel_requested.load(std::memory_order_acquire)) {
		return AsyncStepStatus::IDLE;
	}
	const int grp = group_for_mode(next_mode);
	if (grp < int(GROUP_COUNT)) {
		MutexLock lock(lazy_validate_mutex);
		lazy_validate_failed_mask |= (1u << uint32_t(next_mode));
		return AsyncStepStatus::IN_PROGRESS;
	}
	{
		MutexLock lock(validate_prewarm_mutex);
		prewarm_active_group = grp;
		prewarm_active_mode = int(next_mode);
		prewarm_active_phase = GroupPhase::SHADER_COMPILING;
		prewarm_group_starting = true;
	}
	const bool started = shader->version_start_group_compile(shader_version, grp);
	if (!started) {
		// Group compile did not start (e.g. variant array retired or already enabled).
		// Never block on version_get_shader() while another thread may still be compiling;
		// only advance if non-blocking completion check succeeds, otherwise fail cleanly
		// so step_post_ready_validate_prewarm() never wedges IN_PROGRESS forever.
		if (shader->version_is_group_compile_done(shader_version, grp) &&
				shader->version_finish_group_compile_optional(shader_version, grp, true)) {
			MutexLock lock(validate_prewarm_mutex);
			prewarm_group_starting = false;
			prewarm_active_phase = GroupPhase::SHADER_DONE_AWAITING_PIPELINE;
			return AsyncStepStatus::IN_PROGRESS;
		}
		{
			MutexLock lock(validate_prewarm_mutex);
			prewarm_group_starting = false;
			prewarm_active_group = -1;
			prewarm_active_mode = -1;
			prewarm_active_phase = GroupPhase::NONE;
		}
		{
			MutexLock lock(lazy_validate_mutex);
			lazy_validate_failed_mask |= (1u << uint32_t(next_mode));
		}
		return AsyncStepStatus::IN_PROGRESS;
	}
	{
		MutexLock lock(validate_prewarm_mutex);
		prewarm_group_starting = false;
	}
	return AsyncStepStatus::IN_PROGRESS;
}

ParticlesExternalGuard::AsyncStepStatus ParticlesExternalGuard::step_async_prepare(bool p_paused) {
	if (ready) {
		return AsyncStepStatus::COMPLETED;
	}
	const Error term = get_terminal_error();
	if (term != ERR_UNCONFIGURED && term != OK) {
		return AsyncStepStatus::FAILED;
	}
	if (cancel_requested.load(std::memory_order_acquire) || _require_main_render_thread() != OK) {
		return AsyncStepStatus::IDLE;
	}

	// Reap any finished background phase first (even when paused, so completed work is never orphaned).
	if (active_phase == GroupPhase::PIPELINE_CREATING || active_phase == GroupPhase::SHADER_COMPILING) {
		const Error err = _adopt_or_sync_active_group(false);
		if (err == ERR_BUSY) {
			return AsyncStepStatus::IN_PROGRESS;
		}
		if (err != OK) {
			if (cancel_requested.load(std::memory_order_acquire)) {
				return AsyncStepStatus::IDLE;
			}
			(void)_clear_pipeline_prefix();
			_mark_terminal_error(err);
			return AsyncStepStatus::FAILED;
		}
	}

	if (active_phase == GroupPhase::SHADER_DONE_AWAITING_PIPELINE) {
		if (p_paused || cancel_requested.load(std::memory_order_acquire)) {
			return AsyncStepStatus::IDLE;
		}
		if (!_kick_pipeline_create_for_active_group()) {
			(void)_clear_pipeline_prefix();
			_mark_terminal_error(ERR_CANT_CREATE);
			return AsyncStepStatus::FAILED;
		}
		return AsyncStepStatus::IN_PROGRESS;
	}

	const uint32_t all_groups_mask = (1u << GROUP_COUNT) - 1u;
	if ((completed_group_mask & all_groups_mask) == all_groups_mask) {
		ready = true;
		terminal_error_atomic.store(int(OK), std::memory_order_release);
		_update_progress_atomics();
		return AsyncStepStatus::COMPLETED;
	}

	if (p_paused || cancel_requested.load(std::memory_order_acquire)) {
		return AsyncStepStatus::IDLE;
	}

	const Error shell_err = _initialize_shader_shell_impl();
	if (shell_err != OK) {
		return AsyncStepStatus::FAILED;
	}

	for (uint32_t g = 0; g < GROUP_COUNT; ++g) {
		if ((completed_group_mask & (1u << g)) != 0u) {
			continue;
		}
		if (g == FUSED_GROUP_INDEX && !supports_fused) {
			completed_group_mask |= (1u << g);
			_update_progress_atomics();
			continue;
		}
		{
			MutexLock lock(async_state_mutex);
			active_group = int(g);
			active_phase = GroupPhase::SHADER_COMPILING;
			group_compile_starting = true;
		}
		shader->version_start_group_compile(shader_version, int(g));
		{
			MutexLock lock(async_state_mutex);
			group_compile_starting = false;
		}
		return AsyncStepStatus::IN_PROGRESS;
	}

	ready = true;
	terminal_error_atomic.store(int(OK), std::memory_order_release);
	_update_progress_atomics();
	return AsyncStepStatus::COMPLETED;
}

Error ParticlesExternalGuard::_prepare_pipelines_impl() {
	if (ready) {
		return OK;
	}
	const Error term = get_terminal_error();
	if (term != ERR_UNCONFIGURED && term != OK) {
		return term;
	}
	cancel_requested.store(false, std::memory_order_release);
	RenderingDeviceDriver::ScopedScudoPurgeDefer scudo_defer;

	// Drain any already-started async group without throwing away completed groups.
	if (active_phase != GroupPhase::NONE) {
		const Error active_err = _adopt_or_sync_active_group(true);
		if (active_err != OK) {
			const Error cleanup = _clear_pipeline_prefix();
			const Error final_err = cleanup == OK ? active_err : cleanup;
			_mark_terminal_error(final_err);
			return final_err;
		}
	}

	const Error shell_err = _initialize_shader_shell_impl();
	if (shell_err != OK) {
		return shell_err;
	}

	for (uint32_t g = 0; g < GROUP_COUNT; ++g) {
		if ((completed_group_mask & (1u << g)) != 0u) {
			continue;
		}
		if (g == FUSED_GROUP_INDEX && !supports_fused) {
			completed_group_mask |= (1u << g);
			_update_progress_atomics();
			continue;
		}
		shader->version_start_group_compile(shader_version, int(g));
		if (!shader->version_finish_group_compile(shader_version, int(g))) {
			const Error cleanup = _clear_pipeline_prefix();
			const Error final_err = cleanup == OK ? ERR_CANT_CREATE : cleanup;
			_mark_terminal_error(final_err);
			return final_err;
		}
		const Error pipe_err = _create_group_pipelines_sync(int(g));
		if (pipe_err != OK) {
			const Error cleanup = _clear_pipeline_prefix();
			const Error final_err = cleanup == OK ? pipe_err : cleanup;
			_mark_terminal_error(final_err);
			return final_err;
		}
	}
	ready = true;
	terminal_error_atomic.store(int(OK), std::memory_order_release);
	_update_progress_atomics();
	return OK;
}

Error ParticlesExternalGuard::_release_pipelines_impl() {
	request_cancel_and_wait_async();
	const Error cleanup = _clear_pipeline_prefix();
	if (cleanup == OK && shader) {
		MutexLock lock(async_state_mutex);
		ParticlesExternalGuardShaderRD *to_delete = shader;
		shader = nullptr;
		memdelete(to_delete);
		initialized = false;
	}
	terminal_error_atomic.store(int(ERR_UNCONFIGURED), std::memory_order_release);
	terminal_done_atomic.store(false, std::memory_order_release);
	completed_groups_atomic.store(0u, std::memory_order_release);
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
	if (is_validate_mode(p_mode)) {
		bool failed = false;
		{
			MutexLock lock(lazy_validate_mutex);
			if (pipelines[p_mode].is_valid()) {
				return pipelines[p_mode];
			}
			failed = (lazy_validate_failed_mask & (1u << uint32_t(p_mode))) != 0u;
		}
		// Strictly non-blocking: enqueue background post-ready prewarm and fail open
		// so frame_pre_draw / draw never stall synchronously on vendor_pipeline_compile_mutex.
		// Never re-request a mode that has permanently failed.
		if (!failed) {
			request_validate_prewarm(1u << uint32_t(p_mode));
		}
		return RID();
	}
	return pipelines[p_mode];
}

RID ParticlesExternalGuard::get_shader(Mode p_mode) {
	if (!ready || p_mode < INIT || p_mode >= MODE_COUNT || _require_main_render_thread() != OK) {
		return RID();
	}
	if (is_validate_mode(p_mode)) {
		bool pipe_ready = false;
		bool failed = false;
		{
			MutexLock lock(lazy_validate_mutex);
			pipe_ready = pipelines[p_mode].is_valid();
			failed = (lazy_validate_failed_mask & (1u << uint32_t(p_mode))) != 0u;
		}
		if (!pipe_ready) {
			if (!failed) {
				request_validate_prewarm(1u << uint32_t(p_mode));
			}
			return RID();
		}
	}
	if (is_fused_mode(p_mode) && pipelines[p_mode].is_null()) {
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
			p_request.record_base != 0 || p_request.record_count != p_request.capacity || p_request.mode_flags != 0 || p_request.reserved1 != 0 || p_max_groups_x == 0) {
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
	uint32_t mode_flags = 0u;
	plan.initialize_mode = INIT;
	plan.validate_mode = VALIDATE;
	plan.finalize_mode = FINALIZE;
	plan.fused_init_finalize_mode = INIT_FINALIZE;
	if (p_instance64) {
		mode_flags |= MODE_FLAG_INSTANCE64 | MODE_FLAG_NO_MOTION;
		if (p_request.capacity == 0) {
			mode_flags |= MODE_FLAG_EMPTY;
		} else {
			if (aux_enabled) {
				mode_flags |= MODE_FLAG_AUX_PARAMS;
			}
			plan.validate_mode = aux_enabled ? VALIDATE_INSTANCE64_AUX : VALIDATE_INSTANCE64;
		}
	} else if (p_request.capacity == 0) {
		// Empty packets omit record descriptors; MODE_FLAG_EMPTY enforces capacity == 0.
		mode_flags |= MODE_FLAG_EMPTY;
	} else if (no_previous_records) {
		mode_flags |= MODE_FLAG_NO_MOTION;
		if (aux_enabled) {
			mode_flags |= MODE_FLAG_AUX_PARAMS;
		}
		plan.validate_mode = aux_enabled ? VALIDATE_NO_MOTION_AUX : VALIDATE_NO_MOTION;
	} else if (aux_enabled) {
		mode_flags |= MODE_FLAG_AUX_PARAMS;
		plan.validate_mode = VALIDATE_AUX;
	}
	plan.initialize = p_request;
	plan.initialize.record_count = 0;
	plan.initialize.mode_flags = mode_flags;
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
		chunk.mode_flags = mode_flags;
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
