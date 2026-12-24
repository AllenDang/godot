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

Vector<ShaderRD::VariantDefine> ParticlesExternalGuard::build_variant_defines() {
	Vector<ShaderRD::VariantDefine> defines;
	defines.resize(MODE_COUNT);
	// Group 0: Core / Instance64 variants (8).
	// Group 1: Standard / Motion / Aux / Empty variants (11).
	// Group 2: Fused MODE_INIT_FINALIZE variants (8).
	// All groups start disabled (default_enabled = false) so cold startup does zero compilation.
	defines.write[INIT] = ShaderRD::VariantDefine(0, "\n#define MODE_INIT\n", false);
	defines.write[VALIDATE] = ShaderRD::VariantDefine(0, "\n#define MODE_VALIDATE\n", false);
	defines.write[FINALIZE] = ShaderRD::VariantDefine(0, "\n#define MODE_FINALIZE\n", false);
	defines.write[INIT_EMPTY] = ShaderRD::VariantDefine(1, "\n#define MODE_INIT\n#define MODE_EMPTY\n", false);
	defines.write[FINALIZE_EMPTY] = ShaderRD::VariantDefine(1, "\n#define MODE_FINALIZE\n#define MODE_EMPTY\n", false);
	defines.write[INIT_NO_MOTION] = ShaderRD::VariantDefine(1, "\n#define MODE_INIT\n#define MOTION_DISABLED\n", false);
	defines.write[VALIDATE_NO_MOTION] = ShaderRD::VariantDefine(1, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n", false);
	defines.write[FINALIZE_NO_MOTION] = ShaderRD::VariantDefine(1, "\n#define MODE_FINALIZE\n#define MOTION_DISABLED\n", false);
	defines.write[INIT_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_INIT\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[VALIDATE_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_VALIDATE\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[FINALIZE_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_FINALIZE\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[INIT_NO_MOTION_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[VALIDATE_NO_MOTION_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[FINALIZE_NO_MOTION_AUX] = ShaderRD::VariantDefine(1, "\n#define MODE_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[INIT_INSTANCE64] = ShaderRD::VariantDefine(0, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[VALIDATE_INSTANCE64] = ShaderRD::VariantDefine(0, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[INIT_INSTANCE64_AUX] = ShaderRD::VariantDefine(0, "\n#define MODE_INIT\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[VALIDATE_INSTANCE64_AUX] = ShaderRD::VariantDefine(0, "\n#define MODE_VALIDATE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[INIT_INSTANCE64_EMPTY] = ShaderRD::VariantDefine(0, "\n#define MODE_INIT\n#define MODE_EMPTY\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[INIT_FINALIZE] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n", false);
	defines.write[INIT_FINALIZE_EMPTY] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MODE_EMPTY\n", false);
	defines.write[INIT_FINALIZE_NO_MOTION] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n", false);
	defines.write[INIT_FINALIZE_AUX] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[INIT_FINALIZE_NO_MOTION_AUX] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n", false);
	defines.write[INIT_FINALIZE_INSTANCE64] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[INIT_FINALIZE_INSTANCE64_AUX] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MOTION_DISABLED\n#define AUX_PARAMS_ENABLED\n#define INSTANCE64_COMPACT\n", false);
	defines.write[INIT_FINALIZE_INSTANCE64_EMPTY] = ShaderRD::VariantDefine(2, "\n#define MODE_INIT_FINALIZE\n#define MODE_EMPTY\n#define MOTION_DISABLED\n#define INSTANCE64_COMPACT\n", false);
	return defines;
}

void ParticlesExternalGuard::_pipeline_create_task_func(void *p_userdata) {
	AsyncPipelineJob *job = static_cast<AsyncPipelineJob *>(p_userdata);
	for (uint32_t i = 0; i < job->shader_variants.size(); ++i) {
		if (job->cancel_flag != nullptr && job->cancel_flag->load(std::memory_order_acquire)) {
			job->error = ERR_BUSY;
			break;
		}
		const int mode_idx = job->shader_variants[i].first;
		const RID variant = job->shader_variants[i].second;
		if (variant.is_null()) {
			job->error = ERR_CANT_CREATE;
			break;
		}
		const RID pipe = job->rd->compute_pipeline_create(variant);
		if (pipe.is_null()) {
			job->error = ERR_CANT_CREATE;
			break;
		}
		job->created_pipelines.push_back({ mode_idx, pipe });
	}
	job->finished.store(true, std::memory_order_release);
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

	WorkerThreadPool::TaskID task_to_wait = WorkerThreadPool::INVALID_TASK_ID;
	AsyncPipelineJob *job_to_free = nullptr;
	int compiling_group = -1;
	ParticlesExternalGuardShaderRD *compiling_shader = nullptr;
	RID compiling_version;

	{
		MutexLock lock(async_state_mutex);
		if (active_phase == GroupPhase::PIPELINE_CREATING) {
			task_to_wait = active_pipeline_task;
			active_pipeline_task = WorkerThreadPool::INVALID_TASK_ID;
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

	if (task_to_wait != WorkerThreadPool::INVALID_TASK_ID) {
		if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
			wtp->wait_for_task_completion(task_to_wait);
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
	if (compiling_group >= 0 && compiling_shader != nullptr && compiling_version.is_valid()) {
		(void)compiling_shader->version_finish_group_compile(compiling_version, compiling_group);
	}
}

bool ParticlesExternalGuard::is_bg_idle() const {
	MutexLock lock(async_state_mutex);
	if (group_compile_starting) {
		return false;
	}
	if (active_phase == GroupPhase::PIPELINE_CREATING) {
		return active_pipeline_job == nullptr || active_pipeline_job->finished.load(std::memory_order_acquire);
	}
	if (active_phase == GroupPhase::SHADER_COMPILING && active_group >= 0 && shader != nullptr && shader_version.is_valid()) {
		return shader->version_is_group_compile_done(shader_version, active_group);
	}
	return true;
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
	if (shader || active_pipeline_task != WorkerThreadPool::INVALID_TASK_ID || active_pipeline_job != nullptr) {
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
	{
		MutexLock lock(async_state_mutex);
		active_pipeline_job = job;
		active_phase = GroupPhase::PIPELINE_CREATING;
		active_pipeline_task = wtp->add_native_task(&_pipeline_create_task_func, job, false, "ExternalGuardPipelineCreate");
	}
	return true;
}

Error ParticlesExternalGuard::_create_group_pipelines_sync(int p_group) {
	RD *rd = RD::get_singleton();
	if (!rd || !shader || shader_version.is_null()) {
		return ERR_UNAVAILABLE;
	}
	const LocalVector<int> &group_variants = shader->get_group_to_variants(p_group);
	for (uint32_t i = 0; i < group_variants.size(); ++i) {
		const int mode_idx = group_variants[i];
		if (!shader->is_variant_enabled(mode_idx)) {
			pipelines[mode_idx] = RID();
			continue;
		}
		const RID variant = shader->version_get_shader(shader_version, mode_idx);
		if (variant.is_null() || !shader->version_is_valid(shader_version)) {
			return ERR_CANT_CREATE;
		}
		pipelines[mode_idx] = rd->compute_pipeline_create(variant);
		if (pipelines[mode_idx].is_null() || !rd->compute_pipeline_is_valid(pipelines[mode_idx])) {
			return ERR_CANT_CREATE;
		}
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
		WorkerThreadPool::TaskID task_id = WorkerThreadPool::INVALID_TASK_ID;
		AsyncPipelineJob *job = nullptr;
		const int finished_group = active_group;
		{
			MutexLock lock(async_state_mutex);
			task_id = active_pipeline_task;
			active_pipeline_task = WorkerThreadPool::INVALID_TASK_ID;
			job = active_pipeline_job;
			active_pipeline_job = nullptr;
			active_group = -1;
			active_phase = GroupPhase::NONE;
		}
		if (task_id != WorkerThreadPool::INVALID_TASK_ID) {
			if (WorkerThreadPool *wtp = WorkerThreadPool::get_singleton()) {
				wtp->wait_for_task_completion(task_id);
			}
		}
		if (job == nullptr) {
			return ERR_BUG;
		}
		RD *rd = RD::get_singleton();
		Error job_err = job->error;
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
	return pipelines[p_mode];
}

RID ParticlesExternalGuard::get_shader(Mode p_mode) {
	if (!ready || p_mode < INIT || p_mode >= MODE_COUNT || _require_main_render_thread() != OK) {
		return RID();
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
