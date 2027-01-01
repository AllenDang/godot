/**************************************************************************/
/*  deferred_shader_warmup.cpp                                            */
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

#include "deferred_shader_warmup.h"

#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "servers/rendering/rendering_server.h"

namespace RendererRD {

Mutex DeferredShaderWarmup::singleton_mutex;
std::shared_ptr<DeferredShaderWarmup> DeferredShaderWarmup::singleton;

std::shared_ptr<DeferredShaderWarmup> DeferredShaderWarmup::acquire_singleton() {
	MutexLock lock(singleton_mutex);
	return singleton;
}

std::shared_ptr<DeferredShaderWarmup> DeferredShaderWarmup::ensure_singleton() {
	MutexLock lock(singleton_mutex);
	if (!singleton) {
		singleton = std::make_shared<DeferredShaderWarmup>();
	}
	return singleton;
}

void DeferredShaderWarmup::destroy_singleton() {
	std::shared_ptr<DeferredShaderWarmup> old;
	{
		MutexLock lock(singleton_mutex);
		old = std::move(singleton);
	}
}

uint64_t DeferredShaderWarmup::register_task(const TaskCallbacks &p_callbacks) {
	MutexLock lock(mutex);
	Entry entry;
	entry.id = next_id++;
	entry.callbacks = p_callbacks;
	entry.finished = false;
	entries.push_back(entry);
	return entry.id;
}

void DeferredShaderWarmup::unregister_task(uint64_t p_id, bool p_cancel_and_wait) {
	if (p_id == 0) {
		return;
	}
	TaskCallbacks removed_cb;
	bool found = false;
	{
		MutexLock lock(mutex);
		for (uint32_t i = 0; i < entries.size(); ++i) {
			if (entries[i].id == p_id) {
				removed_cb = entries[i].callbacks;
				entries.remove_at(i);
				found = true;
				break;
			}
		}
	}
	if (found && p_cancel_and_wait && removed_cb.cancel_and_wait_fn != nullptr) {
		removed_cb.cancel_and_wait_fn(removed_cb.userdata);
	}
}

void DeferredShaderWarmup::set_paused(bool p_paused) {
	paused.store(p_paused, std::memory_order_release);
}

bool DeferredShaderWarmup::wait_idle_bounded(uint32_t p_timeout_ms) {
	OS *os = OS::get_singleton();
	const uint64_t start_ms = os != nullptr ? os->get_ticks_msec() : 0u;

	while (true) {
		bool all_idle = true;
		{
			MutexLock lock(mutex);
			if (shutting_down.load(std::memory_order_acquire)) {
				return true;
			}
			for (uint32_t i = 0; i < entries.size(); ++i) {
				if (entries[i].callbacks.is_bg_idle_fn != nullptr) {
					if (!entries[i].callbacks.is_bg_idle_fn(entries[i].callbacks.userdata)) {
						all_idle = false;
						break;
					}
				}
			}
		}
		if (all_idle) {
			return true;
		}
		if (p_timeout_ms == 0 || os == nullptr) {
			return false;
		}
		const uint64_t now_ms = os->get_ticks_msec();
		if (now_ms >= start_ms && (now_ms - start_ms) >= p_timeout_ms) {
			return false;
		}
		os->delay_usec(2000);
	}
}

void DeferredShaderWarmup::on_frame_presented() {
	if (shutting_down.load(std::memory_order_acquire)) {
		return;
	}
	const uint32_t presented = frames_presented.fetch_add(1u, std::memory_order_acq_rel) + 1u;
	if (presented < startup_defer_frames.load(std::memory_order_acquire) && !high_priority_requested.load(std::memory_order_acquire)) {
		return;
	}
	step(false);
}

void DeferredShaderWarmup::step(bool p_high_priority) {
	if (shutting_down.load(std::memory_order_acquire)) {
		return;
	}
	if (p_high_priority) {
		high_priority_requested.store(true, std::memory_order_release);
	}
	const bool allow_start = p_high_priority ||
			high_priority_requested.load(std::memory_order_acquire) ||
			frames_presented.load(std::memory_order_acquire) >= startup_defer_frames.load(std::memory_order_acquire);
	if (!allow_start) {
		return;
	}

	const bool is_currently_paused = paused.load(std::memory_order_acquire);

	// Strictly serialize across registered tasks so at most 1 shader/pipeline group
	// is ever in flight system-wide. Never hold `mutex` while executing `step_fn`.
	while (!shutting_down.load(std::memory_order_acquire)) {
		uint64_t target_id = 0;
		TaskCallbacks target_cb;
		{
			MutexLock lock(mutex);
			// Three-pass scan:
			// 0: required startup tasks (!optional_post_ready)
			// 1: optional_post_ready tasks with pending requested priority work
			// 2: unrequested optional_post_ready tasks that do not declare a priority predicate
			for (uint32_t pass = 0; pass < 3u && target_id == 0; ++pass) {
				for (uint32_t i = 0; i < entries.size(); ++i) {
					const Entry &entry = entries[i];
					if (entry.finished || entry.callbacks.step_fn == nullptr) {
						continue;
					}
					if (pass == 0u) {
						if (!entry.callbacks.optional_post_ready) {
							target_id = entry.id;
							target_cb = entry.callbacks;
							break;
						}
					} else if (pass == 1u) {
						if (entry.callbacks.optional_post_ready &&
								entry.callbacks.has_priority_work != nullptr &&
								entry.callbacks.has_priority_work(entry.callbacks.userdata)) {
							target_id = entry.id;
							target_cb = entry.callbacks;
							break;
						}
					} else {
						if (entry.callbacks.optional_post_ready &&
								entry.callbacks.has_priority_work == nullptr) {
							target_id = entry.id;
							target_cb = entry.callbacks;
							break;
						}
					}
				}
			}
		}
		if (target_id == 0) {
			return;
		}

		const StepResult result = target_cb.step_fn(target_cb.userdata, is_currently_paused);
		if (result == StepResult::DONE) {
			{
				MutexLock lock(mutex);
				for (uint32_t i = 0; i < entries.size(); ++i) {
					if (entries[i].id == target_id) {
						entries[i].finished = true;
						break;
					}
				}
			}
			// If not paused, allow the next registered task to kick immediately on this step.
			if (is_currently_paused) {
				return;
			}
			continue;
		}
		// IN_PROGRESS or IDLE (e.g. paused): stop here to preserve the <= 1 active group invariant.
		return;
	}
}

void DeferredShaderWarmup::_step_high_priority_on_render_thread() {
	if (std::shared_ptr<DeferredShaderWarmup> w = DeferredShaderWarmup::acquire_singleton()) {
		w->rt_step_queued.store(false, std::memory_order_release);
		const bool hp = w->high_priority_requested.load(std::memory_order_acquire);
		w->step(hp);
	}
}

void DeferredShaderWarmup::step_high_priority() {
	request_step(true);
}

void DeferredShaderWarmup::request_step(bool p_high_priority) {
	if (shutting_down.load(std::memory_order_acquire)) {
		return;
	}
	if (p_high_priority) {
		high_priority_requested.store(true, std::memory_order_release);
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs == nullptr || rs->is_on_render_thread()) {
		step(p_high_priority);
		return;
	}
	if (!rt_step_queued.exchange(true, std::memory_order_acq_rel)) {
		rs->call_on_render_thread(callable_mp_static(&DeferredShaderWarmup::_step_high_priority_on_render_thread));
	}
}

void DeferredShaderWarmup::mark_high_priority_pending() {
	if (shutting_down.load(std::memory_order_acquire)) {
		return;
	}
	high_priority_requested.store(true, std::memory_order_release);
}

bool DeferredShaderWarmup::get_status(bool &r_done, uint32_t &r_completed_groups, uint32_t &r_total_groups, bool &r_paused) const {
	MutexLock lock(mutex);
	if (shutting_down.load(std::memory_order_acquire)) {
		return false;
	}
	r_paused = paused.load(std::memory_order_acquire);
	uint32_t completed = 0;
	uint32_t total = 0;
	bool all_done = true;

	for (uint32_t i = 0; i < entries.size(); ++i) {
		if (entries[i].callbacks.optional_post_ready) {
			continue;
		}
		if (entries[i].callbacks.progress_fn != nullptr) {
			const Progress p = entries[i].callbacks.progress_fn(entries[i].callbacks.userdata);
			completed += p.completed_groups;
			total += p.total_groups;
			if (!p.done) {
				all_done = false;
			}
		} else if (!entries[i].finished) {
			all_done = false;
		}
	}
	r_completed_groups = completed;
	r_total_groups = total;
	r_done = all_done;
	return true;
}

void DeferredShaderWarmup::shutdown_and_wait() {
	shutting_down.store(true, std::memory_order_release);
	paused.store(true, std::memory_order_release);

	LocalVector<TaskCallbacks> to_cancel;
	{
		MutexLock lock(mutex);
		to_cancel.reserve(entries.size());
		for (uint32_t i = 0; i < entries.size(); ++i) {
			to_cancel.push_back(entries[i].callbacks);
		}
		entries.clear();
	}
	for (uint32_t i = 0; i < to_cancel.size(); ++i) {
		if (to_cancel[i].cancel_and_wait_fn != nullptr) {
			to_cancel[i].cancel_and_wait_fn(to_cancel[i].userdata);
		}
	}
}

void DeferredShaderWarmup::set_startup_defer_frames(uint32_t p_frames) {
	startup_defer_frames.store(p_frames, std::memory_order_release);
}

} // namespace RendererRD
