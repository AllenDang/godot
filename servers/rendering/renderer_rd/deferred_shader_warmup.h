/**************************************************************************/
/*  deferred_shader_warmup.h                                              */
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

#pragma once

#include "core/os/mutex.h"
#include "core/string/ustring.h"
#include "core/templates/local_vector.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace RendererRD {

// Unified post-startup background shader/pipeline warmup scheduler.
// Guarantees zero synchronous cold-start blocking before the first 5 stable frames
// have presented, keeps at most 1 active compilation group in flight across all
// registered subsystems, pauses/drains cleanly on mobile backgrounding, and cancels
// safely before teardown.
class DeferredShaderWarmup {
public:
	enum class StepResult {
		IDLE,
		IN_PROGRESS,
		DONE,
	};

	struct Progress {
		uint32_t completed_groups = 0;
		uint32_t total_groups = 0;
		bool done = false;
	};

	struct TaskCallbacks {
		String name;
		void *userdata = nullptr;
		// Called on RenderThread: advances at most 1 group without blocking.
		StepResult (*step_fn)(void *p_userdata, bool p_paused) = nullptr;
		// Thread-safe progress snapshot (callable from MainThread or RenderThread).
		Progress (*progress_fn)(void *p_userdata) = nullptr;
		// Thread-safe query returning true iff zero background tasks are running.
		bool (*is_bg_idle_fn)(void *p_userdata) = nullptr;
		// Called on RenderThread during shutdown/unregister to cancel and join tasks.
		void (*cancel_and_wait_fn)(void *p_userdata) = nullptr;
		// When true, this task runs asynchronously AFTER required startup tasks
		// and does NOT block get_status() `done` (keeps startup warmup drain fast).
		bool optional_post_ready = false;
		// Optional thread-safe predicate returning true when an optional_post_ready task
		// has pending requested work and must run strictly before unrequested optional tasks.
		bool (*has_priority_work)(void *p_userdata) = nullptr;
	};

	static constexpr uint32_t DEFAULT_STARTUP_DEFER_FRAMES = 5u;

private:
	struct Entry {
		uint64_t id = 0;
		TaskCallbacks callbacks;
		bool finished = false;
	};

	static Mutex singleton_mutex;
	static std::shared_ptr<DeferredShaderWarmup> singleton;

	mutable Mutex mutex;
	LocalVector<Entry> entries;
	uint64_t next_id = 1;
	std::atomic<uint32_t> startup_defer_frames{ DEFAULT_STARTUP_DEFER_FRAMES };
	std::atomic<uint32_t> frames_presented{ 0 };
	std::atomic<bool> high_priority_requested{ false };
	std::atomic<bool> paused{ false };
	std::atomic<bool> shutting_down{ false };
	std::atomic<bool> rt_step_queued{ false };

	static void _step_high_priority_on_render_thread();

public:
	static std::shared_ptr<DeferredShaderWarmup> acquire_singleton();
	static std::shared_ptr<DeferredShaderWarmup> ensure_singleton();
	static void destroy_singleton();

	DeferredShaderWarmup() = default;
	~DeferredShaderWarmup() = default;

	uint64_t register_task(const TaskCallbacks &p_callbacks);
	void unregister_task(uint64_t p_id, bool p_cancel_and_wait = false);

	// Thread-safe lifecycle controls.
	void set_paused(bool p_paused);
	bool is_paused() const { return paused.load(std::memory_order_acquire); }
	bool is_shutting_down() const { return shutting_down.load(std::memory_order_acquire); }
	bool wait_idle_bounded(uint32_t p_timeout_ms);

	// Called on RenderThread from RendererCompositorRD::end_frame().
	void on_frame_presented();

	// Called on RenderThread to advance at most 1 active registered task/group.
	void step(bool p_high_priority = false);

	// Thread-safe step triggers (callable from MainThread or RenderThread).
	void step_high_priority();
	void request_step(bool p_high_priority);
	// Lock-free atomic flag only: bypasses startup_defer_frames on the next end_frame()
	// without flushing RS command_queue or invoking step() inline under caller locks.
	void mark_high_priority_pending();

	// Thread-safe aggregated status across all registered tasks; returns false if shutting down.
	bool get_status(bool &r_done, uint32_t &r_completed_groups, uint32_t &r_total_groups, bool &r_paused) const;

	// Called on RenderThread during teardown before subsystems release shaders/pipelines.
	void shutdown_and_wait();

	void set_startup_defer_frames(uint32_t p_frames);
	uint32_t get_frames_presented() const { return frames_presented.load(std::memory_order_acquire); }
};

} // namespace RendererRD
