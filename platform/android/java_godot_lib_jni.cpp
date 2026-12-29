/**************************************************************************/
/*  java_godot_lib_jni.cpp                                                */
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

#include "java_godot_lib_jni.h"

#include "android_input_handler.h"
#include "api/java_class_wrapper.h"
#include "dir_access_jandroid.h"
#include "display_server_android.h"
#include "file_access_android.h"
#include "file_access_filesystem_jandroid.h"
#include "java_godot_io_wrapper.h"
#include "java_godot_wrapper.h"
#include "jni_utils.h"
#include "net_socket_android.h"
#include "os_android.h"
#include "plugin/godot_plugin_jni.h"
#include "thread_jandroid.h"
#include "tts_android.h"

#include "core/config/engine.h"
#include "core/config/project_settings.h"
#include "core/input/input.h"
#include "core/os/main_loop.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "core/os/thread_safe.h"
#include "core/profiling/profiling.h"
#include "main/main.h"
#include "servers/audio/audio_server.h"
#include "servers/camera/camera_server.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"

#ifndef XR_DISABLED
#include "servers/xr/xr_server.h"
#endif // XR_DISABLED

#ifdef TOOLS_ENABLED
#include "editor/settings/editor_settings.h"
#endif

#include <android/asset_manager_jni.h>
#include <android/input.h>
#include <android/native_window_jni.h>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>

#ifdef ANDROID_ENABLED
namespace {

struct APerformanceHintManager;
struct APerformanceHintSession;
struct AWorkDuration;

struct AndroidAdpfSession {
	using GetManagerFn = APerformanceHintManager *(*)();
	using CreateSessionFn = APerformanceHintSession *(*)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
	using UpdateTargetFn = int (*)(APerformanceHintSession *, int64_t);
	using ReportActualFn = int (*)(APerformanceHintSession *, int64_t);
	using ReportActual2Fn = int (*)(APerformanceHintSession *, AWorkDuration *);
	using CloseSessionFn = void (*)(APerformanceHintSession *);
	using WorkDurationCreateFn = AWorkDuration *(*)();
	using WorkDurationReleaseFn = void (*)(AWorkDuration *);
	using WorkDurationSetStartFn = void (*)(AWorkDuration *, int64_t);
	using WorkDurationSetTotalFn = void (*)(AWorkDuration *, int64_t);
	using WorkDurationSetCpuFn = void (*)(AWorkDuration *, int64_t);
	using WorkDurationSetGpuFn = void (*)(AWorkDuration *, int64_t);

	static constexpr int64_t kMaxValidWorkDurationNs = 100000000LL; // 100 ms sanity bound
	static constexpr int64_t kMaxValidGpuDurationNs = kMaxValidWorkDurationNs;
	static constexpr int64_t kMinTargetDurationNs = 8333333LL; // 120 Hz floor
	static constexpr int64_t kMaxTargetDurationNs = 16666667LL; // 60 Hz ceiling (uncapped)
	static constexpr int64_t kMaxCappedTargetDurationNs = 33333333LL; // 30 Hz ceiling when Engine::max_fps is explicitly set
	static constexpr uint32_t kRefreshPollIntervalFrames = 30u;

	Mutex mutex;
	void *libandroid = nullptr;
	GetManagerFn fn_get_manager = nullptr;
	CreateSessionFn fn_create_session = nullptr;
	UpdateTargetFn fn_update_target = nullptr;
	ReportActualFn fn_report_actual = nullptr;
	ReportActual2Fn fn_report_actual2 = nullptr;
	CloseSessionFn fn_close_session = nullptr;
	WorkDurationCreateFn fn_work_duration_create = nullptr;
	WorkDurationReleaseFn fn_work_duration_release = nullptr;
	WorkDurationSetStartFn fn_work_duration_set_start = nullptr;
	WorkDurationSetTotalFn fn_work_duration_set_total = nullptr;
	WorkDurationSetCpuFn fn_work_duration_set_cpu = nullptr;
	WorkDurationSetGpuFn fn_work_duration_set_gpu = nullptr;
	APerformanceHintSession *session = nullptr;
	AWorkDuration *work_duration = nullptr;
	int64_t target_ns = 0;
	uint32_t refresh_poll_counter = 0;
	bool resolved = false;

	bool has_v2_locked() const {
		return fn_report_actual2 != nullptr &&
				fn_work_duration_create != nullptr &&
				fn_work_duration_release != nullptr &&
				fn_work_duration_set_start != nullptr &&
				fn_work_duration_set_total != nullptr &&
				fn_work_duration_set_cpu != nullptr &&
				fn_work_duration_set_gpu != nullptr;
	}

	void ensure_resolved_locked() {
		if (resolved) {
			return;
		}
		resolved = true;
		libandroid = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
		void *handle = libandroid ? libandroid : RTLD_DEFAULT;
		fn_get_manager = reinterpret_cast<GetManagerFn>(dlsym(handle, "APerformanceHint_getManager"));
		fn_create_session = reinterpret_cast<CreateSessionFn>(dlsym(handle, "APerformanceHint_createSession"));
		fn_update_target = reinterpret_cast<UpdateTargetFn>(dlsym(handle, "APerformanceHint_updateTargetWorkDuration"));
		fn_report_actual = reinterpret_cast<ReportActualFn>(dlsym(handle, "APerformanceHint_reportActualWorkDuration"));
		fn_report_actual2 = reinterpret_cast<ReportActual2Fn>(dlsym(handle, "APerformanceHint_reportActualWorkDuration2"));
		fn_close_session = reinterpret_cast<CloseSessionFn>(dlsym(handle, "APerformanceHint_closeSession"));
		fn_work_duration_create = reinterpret_cast<WorkDurationCreateFn>(dlsym(handle, "AWorkDuration_create"));
		fn_work_duration_release = reinterpret_cast<WorkDurationReleaseFn>(dlsym(handle, "AWorkDuration_release"));
		fn_work_duration_set_start = reinterpret_cast<WorkDurationSetStartFn>(dlsym(handle, "AWorkDuration_setWorkPeriodStartTimestampNanos"));
		fn_work_duration_set_total = reinterpret_cast<WorkDurationSetTotalFn>(dlsym(handle, "AWorkDuration_setActualTotalDurationNanos"));
		fn_work_duration_set_cpu = reinterpret_cast<WorkDurationSetCpuFn>(dlsym(handle, "AWorkDuration_setActualCpuDurationNanos"));
		fn_work_duration_set_gpu = reinterpret_cast<WorkDurationSetGpuFn>(dlsym(handle, "AWorkDuration_setActualGpuDurationNanos"));
	}

	static int64_t compute_target_ns() {
		int64_t computed_ns = kMaxTargetDurationNs;
		if (DisplayServerAndroid *dsa = DisplayServerAndroid::get_singleton()) {
			const float refresh_hz = dsa->screen_get_refresh_rate();
			if (refresh_hz > 1.0f) {
				computed_ns = static_cast<int64_t>(1000000000.0 / static_cast<double>(refresh_hz));
			}
		}
		// Keep uncapped ADPF target aligned with the actual 60Hz-120Hz display refresh
		// and never over-relax beyond 16.67ms if LTPO drops to 30Hz/48Hz during heavy frames.
		computed_ns = CLAMP(computed_ns, kMinTargetDurationNs, kMaxTargetDurationNs);
		if (Engine *engine = Engine::get_singleton()) {
			const int max_fps = engine->get_max_fps();
			if (max_fps > 0) {
				const int64_t max_fps_ns = static_cast<int64_t>(1000000000.0 / static_cast<double>(max_fps));
				computed_ns = CLAMP(MAX(computed_ns, max_fps_ns), kMinTargetDurationNs, kMaxCappedTargetDurationNs);
			}
		}
		return computed_ns;
	}

	void start() {
		MutexLock lock(mutex);
		if (session != nullptr) {
			return;
		}
		ensure_resolved_locked();
		if (!fn_get_manager || !fn_create_session || !fn_report_actual || !fn_close_session) {
			return;
		}
		APerformanceHintManager *mgr = fn_get_manager();
		if (!mgr) {
			return;
		}
		const int32_t tid = static_cast<int32_t>(gettid());
		const int64_t initial_target_ns = compute_target_ns();
		session = fn_create_session(mgr, &tid, 1u, initial_target_ns);
		if (session != nullptr) {
			target_ns = initial_target_ns;
			refresh_poll_counter = 0;
			if (has_v2_locked() && work_duration == nullptr) {
				work_duration = fn_work_duration_create();
			}
			print_line(vformat("[ADPF] session created target_ns=%s v2=%d", String::num_int64(target_ns), (has_v2_locked() && work_duration != nullptr) ? 1 : 0));
		}
	}

	void report_frame(int64_t p_work_start_ns, int64_t p_active_work_wall_ns, int64_t p_step_wall_ns, int64_t p_actual_gpu_ns) {
		const int64_t valid_cpu_ns = (p_active_work_wall_ns > 0) ? MIN(p_active_work_wall_ns, kMaxValidWorkDurationNs) : 0;
		const int64_t valid_step_wall_ns = (p_step_wall_ns > 0) ? MIN(p_step_wall_ns, kMaxValidWorkDurationNs) : 0;
		const int64_t valid_gpu_ns = (p_actual_gpu_ns > 0 && p_actual_gpu_ns < kMaxValidGpuDurationNs) ? p_actual_gpu_ns : 0;
		if (valid_cpu_ns <= 0 && valid_gpu_ns <= 0 && valid_step_wall_ns <= 0) {
			return;
		}
		MutexLock lock(mutex);
		if (!session || !fn_report_actual) {
			return;
		}
		if (fn_update_target && (++refresh_poll_counter >= kRefreshPollIntervalFrames)) {
			refresh_poll_counter = 0;
			const int64_t desired_target_ns = compute_target_ns();
			if (desired_target_ns != target_ns) {
				if (fn_update_target(session, desired_target_ns) == 0) {
					target_ns = desired_target_ns;
				}
			}
		}
		const int64_t active_target_ns = (target_ns > 0) ? target_ns : kMaxTargetDurationNs;
		int64_t total_ns = MAX(valid_cpu_ns, valid_gpu_ns);
		// When GPU load exceeds half the frame budget, include serial CPU-before-GPU
		// critical-path latency (with up to 12.5% boost headroom above target) so
		// PowerHAL keeps GPU OPP 1 step higher instead of hunting across the VSync cliff.
		if (valid_gpu_ns > (active_target_ns / 2) && valid_cpu_ns > 0) {
			total_ns = MAX(total_ns, MIN(valid_cpu_ns + valid_gpu_ns, active_target_ns + (active_target_ns / 8)));
		}
		// Whenever true wall-clock frame time overruns the target budget (beyond 6.25%
		// VSync jitter tolerance), always report at least the true wall overrun so
		// PowerHAL boosts instead of downclocking CPU/GPU during blocking waits.
		const int64_t overrun_threshold_ns = active_target_ns + (active_target_ns / 16);
		if (valid_step_wall_ns > overrun_threshold_ns) {
			total_ns = MAX(total_ns, valid_step_wall_ns);
		}
		if (total_ns <= 0) {
			return;
		}
		if (has_v2_locked() && work_duration != nullptr && valid_gpu_ns > 0 && p_work_start_ns > 0) {
			fn_work_duration_set_start(work_duration, p_work_start_ns);
			fn_work_duration_set_total(work_duration, total_ns);
			fn_work_duration_set_cpu(work_duration, valid_cpu_ns > 0 ? valid_cpu_ns : total_ns);
			fn_work_duration_set_gpu(work_duration, valid_gpu_ns);
			if (fn_report_actual2(session, work_duration) == 0) {
				return;
			}
		}
		fn_report_actual(session, total_ns);
	}

	void stop() {
		MutexLock lock(mutex);
		if (work_duration != nullptr && fn_work_duration_release != nullptr) {
			fn_work_duration_release(work_duration);
			work_duration = nullptr;
		}
		if (session != nullptr && fn_close_session != nullptr) {
			fn_close_session(session);
			session = nullptr;
			target_ns = 0;
			refresh_poll_counter = 0;
		}
	}
};

static AndroidAdpfSession &get_adpf_session() {
	static AndroidAdpfSession s_adpf;
	return s_adpf;
}

} // namespace
#endif

static JavaClassWrapper *java_class_wrapper = nullptr;
static OS_Android *os_android = nullptr;
static AndroidInputHandler *input_handler = nullptr;
static GodotJavaWrapper *godot_java = nullptr;
static GodotIOJavaWrapper *godot_io_java = nullptr;

enum StartupStep {
	STEP_TERMINATED = -1,
	STEP_SETUP,
	STEP_SHOW_LOGO,
	STEP_STARTED
};

static SafeNumeric<int> step; // Shared between UI and render threads
static SafeFlag main_loop_begun;

static Vector3 accelerometer;
static Vector3 gravity;
static Vector3 magnetometer;
static Vector3 gyroscope;

void cleanup_android_singletons() {
	unregister_plugins_singletons();

	if (java_class_wrapper) {
		if (Engine::get_singleton() && Engine::get_singleton()->has_singleton("JavaClassWrapper")) {
			Engine::get_singleton()->remove_singleton("JavaClassWrapper");
		}
		memdelete(java_class_wrapper);
		java_class_wrapper = nullptr;
	}
}

static void _terminate(JNIEnv *env, bool p_restart = false) {
	const int previous_step = step.get();
	if (previous_step == STEP_TERMINATED) {
		return;
	}

	step.set(STEP_TERMINATED); // Ensure no further steps are attempted and no further events are sent

#ifdef ANDROID_ENABLED
	get_adpf_session().stop();
#endif

	// lets cleanup
	if (previous_step <= STEP_SETUP) {
		// Main::setup2() has not completed, so Main::cleanup() may take the
		// core-only unwind path without calling OS_Android::finalize().
		cleanup_android_singletons();
	}

	// Whether restarting is handled by 'Main::cleanup()'
	bool restart_on_cleanup = false;
	if (os_android) {
		restart_on_cleanup = os_android->is_restart_on_exit_set();
		// Defer main_loop_end() into Main::cleanup() -> OS_Android::delete_main_loop()
		// and Android singleton teardown into OS_Android::finalize() so guarded
		// GDExtensions can preflight and deinitialize while SceneTree::root and
		// Android plugin singletons are still alive (matching desktop and iOS shutdown order).
		main_loop_begun.clear_if_set();
		Main::cleanup();
	}

	if (Engine::get_singleton()) {
		cleanup_android_singletons();
	}
	if (input_handler) {
		delete input_handler;
		input_handler = nullptr;
	}
	if (os_android) {
		delete os_android;
		os_android = nullptr;
	}
	if (godot_io_java) {
		delete godot_io_java;
	}

	TTS_Android::terminate();
	FileAccessAndroid::terminate();
	DirAccessJAndroid::terminate();
	FileAccessFilesystemJAndroid::terminate();
	NetSocketAndroid::terminate();

	cleanup_android_class_loader();
	godot_cleanup_profiler();

	if (godot_java) {
		godot_java->on_godot_terminating(env);
		if (!restart_on_cleanup) {
			if (p_restart) {
				godot_java->restart(env);
			} else {
				godot_java->force_quit(env);
			}
		}
		delete godot_java;
	}
}

static String rendering_source_to_string(OS::RenderingSource p_source) {
	switch (p_source) {
		case OS::RENDERING_SOURCE_DEFAULT:
			return "Default";
		case OS::RENDERING_SOURCE_PROJECT_SETTING:
			return "ProjectSettings";
		case OS::RENDERING_SOURCE_COMMANDLINE:
			return "Commandline";
		case OS::RENDERING_SOURCE_FALLBACK:
			return "Fallback";
		default:
			return "Unknown";
	}
}

extern "C" {

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_setVirtualKeyboardHeight(JNIEnv *env, jclass clazz, jint p_height) {
	if (godot_io_java) {
		godot_io_java->set_vk_height(p_height);
	}
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_initialize(JNIEnv *env, jclass clazz, jobject p_godot_native_bridge, jobject p_asset_manager, jobject p_godot_io, jobject p_net_utils, jobject p_directory_access_handler, jobject p_file_access_handler, jboolean p_use_apk_expansion) {
	godot_init_profiler();

	JavaVM *jvm;
	env->GetJavaVM(&jvm);

	init_thread_jandroid(jvm, env);
	setup_android_class_loader();

	// create our wrapper classes
	godot_java = new GodotJavaWrapper(env, p_godot_native_bridge);
	godot_io_java = new GodotIOJavaWrapper(env, p_godot_io);

	FileAccessAndroid::setup(p_asset_manager);
	DirAccessJAndroid::setup(p_directory_access_handler);
	FileAccessFilesystemJAndroid::setup(p_file_access_handler);
	NetSocketAndroid::setup(p_net_utils);

	os_android = new OS_Android(godot_java, godot_io_java, p_use_apk_expansion);

	return true;
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_ondestroy(JNIEnv *env, jclass clazz) {
	_terminate(env, false);
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_setup(JNIEnv *env, jclass clazz, jobjectArray p_cmdline, jobject p_godot_tts) {
	setup_android_thread();

	const char **cmdline = nullptr;
	jstring *j_cmdline = nullptr;
	int cmdlen = 0;
	if (p_cmdline) {
		cmdlen = env->GetArrayLength(p_cmdline);
		if (cmdlen) {
			cmdline = (const char **)memalloc((cmdlen + 1) * sizeof(const char *));
			ERR_FAIL_NULL_V_MSG(cmdline, false, "Out of memory.");
			cmdline[cmdlen] = nullptr;
			j_cmdline = (jstring *)memalloc(cmdlen * sizeof(jstring));
			ERR_FAIL_NULL_V_MSG(j_cmdline, false, "Out of memory.");

			for (int i = 0; i < cmdlen; i++) {
				jstring string = (jstring)env->GetObjectArrayElement(p_cmdline, i);
				const char *rawString = env->GetStringUTFChars(string, nullptr);

				cmdline[i] = rawString;
				j_cmdline[i] = string;
			}
		}
	}

	Error err = Main::setup(OS_Android::ANDROID_EXEC_PATH, cmdlen, (char **)cmdline, false);
	if (cmdline) {
		if (j_cmdline) {
			for (int i = 0; i < cmdlen; ++i) {
				env->ReleaseStringUTFChars(j_cmdline[i], cmdline[i]);
			}
			memfree(j_cmdline);
		}
		memfree(cmdline);
	}

	// Note: --help and --version return ERR_HELP, but this should be translated to 0 if exit codes are propagated.
	if (err != OK) {
		return false;
	}

	Thread::release_main_thread(); // setup2 will be called from another thread.
	set_current_thread_safe_for_nodes(false);

	TTS_Android::setup(p_godot_tts);

	java_class_wrapper = memnew(JavaClassWrapper);
	return true;
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_resize(JNIEnv *env, jclass clazz, jobject p_surface, jint p_width, jint p_height) {
	if (os_android) {
		os_android->set_display_size(Size2i(p_width, p_height));

		// No need to reset the surface during startup or transient 0x0 teardown.
		if (step.get() > STEP_SETUP) {
			ANativeWindow *prev_native_window = nullptr;
			if (p_surface) {
				prev_native_window = os_android->get_native_window();
				ANativeWindow *native_window = ANativeWindow_fromSurface(env, p_surface);
				os_android->set_native_window(native_window);
			}

			if (p_width <= 0 || p_height <= 0) {
				if (prev_native_window != nullptr) {
					ANativeWindow_release(prev_native_window);
				}
				return;
			}

			DisplayServerAndroid *dsa = DisplayServerAndroid::get_singleton();
			if (dsa != nullptr) {
				dsa->reset_window();
			}
			if (prev_native_window != nullptr) {
				ANativeWindow_release(prev_native_window);
			}
			ERR_FAIL_NULL(dsa);
			dsa->notify_surface_changed(p_width, p_height);
		}
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_newcontext(JNIEnv *env, jclass clazz, jobject p_surface) {
	if (os_android) {
		if (step.get() == STEP_SETUP) {
			// During startup
			if (p_surface) {
				ANativeWindow *native_window = ANativeWindow_fromSurface(env, p_surface);
				os_android->set_native_window(native_window);
			}
		} else {
			// Rendering context recreated because it was lost; restart app to let it reload everything
			_terminate(env, true);
		}
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_back(JNIEnv *env, jclass clazz) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	if (DisplayServerAndroid *dsa = Object::cast_to<DisplayServerAndroid>(DisplayServer::get_singleton())) {
		dsa->send_window_event(DisplayServerEnums::WINDOW_EVENT_GO_BACK_REQUEST);
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_ttsCallback(JNIEnv *env, jclass clazz, jint event, jlong id, jint pos) {
	TTS_Android::_java_utterance_callback(event, id, pos);
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_step(JNIEnv *env, jclass clazz) {
	if (step.get() == STEP_TERMINATED) {
		return true;
	}

	if (step.get() == STEP_SETUP) {
		// Since Godot is initialized on the UI thread, main_thread_id was set to that thread's id,
		// but for Godot purposes, the main thread is the one running the game loop.
		// The logo is shown in the next frame otherwise we run into rendering issues.
		if (Main::setup2(false) != OK) {
			ERR_PRINT("Unable to complete engine setup!");
			OS::get_singleton()->alert("Unable to complete engine setup!");
			_terminate(env, false);
			return false;
		}
		input_handler = new AndroidInputHandler();
		step.increment();
		return true;
	}

	if (step.get() == STEP_SHOW_LOGO) {
		bool xr_enabled = false;
#ifndef XR_DISABLED
		// Unlike PCVR, there's no additional 2D screen onto which to render the boot logo,
		// so we skip this step if xr is enabled.
		if (XRServer::get_xr_mode() == XRServer::XRMODE_DEFAULT) {
			xr_enabled = GLOBAL_GET_CACHED(bool, "xr/shaders/enabled");
		} else {
			xr_enabled = XRServer::get_xr_mode() == XRServer::XRMODE_ON;
		}
#endif // XR_DISABLED
		if (!xr_enabled) {
			Main::setup_boot_logo();
		}

		step.increment();
		return true;
	}

	if (step.get() == STEP_STARTED) {
		if (Main::start() != EXIT_SUCCESS) {
			ERR_PRINT("Unable to start engine!");
			OS::get_singleton()->alert("Unable to start engine!");
			_terminate(env, false);
			return false;
		}

		godot_java->on_godot_setup_completed(env);
		os_android->main_loop_begin();
		main_loop_begun.set();
		godot_java->on_godot_main_loop_started(env);
#ifdef ANDROID_ENABLED
		get_adpf_session().start();
#endif
		step.increment();
	}

	DisplayServerAndroid *dsa = DisplayServerAndroid::get_singleton();
	if (dsa) {
		dsa->process_accelerometer(accelerometer);
		dsa->process_gravity(gravity);
		dsa->process_magnetometer(magnetometer);
		dsa->process_gyroscope(gyroscope);
	}

	bool should_swap_buffers = false;
#ifdef ANDROID_ENABLED
	// Clear any leftover VSync/present wait accumulated before this step.
	if (RenderingDevice *rd = RenderingDevice::get_singleton()) {
		(void)rd->take_frame_vsync_wait_ns();
	}
	// Measure CLOCK_MONOTONIC wall duration across the frame step (capturing
	// blocking kernel/driver/fence waits such as vkQueueSubmit and vkWaitForFences
	// that CLOCK_THREAD_CPUTIME_ID omits), while subtracting intentional VSync
	// sleep inside AcquireNextImageKHR / SwappyVk_queuePresent / QueuePresentKHR
	// on on-budget frames so comfortable 60 FPS scenes do not over-boost.
	struct timespec adpf_t0 = {};
	const bool adpf_has_t0 = (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &adpf_t0) == 0);
	struct timespec adpf_mono_t0 = {};
	const bool adpf_has_mono_t0 = (clock_gettime(CLOCK_MONOTONIC, &adpf_mono_t0) == 0);
#endif
	const bool should_terminate = os_android->main_loop_iterate(&should_swap_buffers);
#ifdef ANDROID_ENABLED
	if (!should_terminate && (adpf_has_mono_t0 || adpf_has_t0)) {
		int64_t thread_cpu_ns = 0;
		if (adpf_has_t0) {
			struct timespec adpf_t1 = {};
			if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &adpf_t1) == 0) {
				thread_cpu_ns = static_cast<int64_t>(adpf_t1.tv_sec - adpf_t0.tv_sec) * 1000000000LL +
						static_cast<int64_t>(adpf_t1.tv_nsec - adpf_t0.tv_nsec);
			}
		}
		int64_t work_start_ns = 0;
		int64_t step_wall_ns = 0;
		if (adpf_has_mono_t0) {
			work_start_ns = static_cast<int64_t>(adpf_mono_t0.tv_sec) * 1000000000LL + static_cast<int64_t>(adpf_mono_t0.tv_nsec);
			struct timespec adpf_mono_t1 = {};
			if (clock_gettime(CLOCK_MONOTONIC, &adpf_mono_t1) == 0) {
				step_wall_ns = static_cast<int64_t>(adpf_mono_t1.tv_sec - adpf_mono_t0.tv_sec) * 1000000000LL +
						static_cast<int64_t>(adpf_mono_t1.tv_nsec - adpf_mono_t0.tv_nsec);
			}
		}
		int64_t actual_gpu_ns = 0;
		int64_t vsync_wait_ns = 0;
		if (RenderingDevice *rd = RenderingDevice::get_singleton()) {
			const uint64_t gpu_ns = rd->get_last_frame_gpu_duration_ns();
			if (gpu_ns > 0 && gpu_ns < static_cast<uint64_t>(AndroidAdpfSession::kMaxValidGpuDurationNs)) {
				actual_gpu_ns = static_cast<int64_t>(gpu_ns);
			}
			const uint64_t wait_ns = rd->take_frame_vsync_wait_ns();
			if (wait_ns > 0 && step_wall_ns > 0) {
				vsync_wait_ns = static_cast<int64_t>(MIN(wait_ns, static_cast<uint64_t>(step_wall_ns)));
			}
		}
		const int64_t active_work_wall_ns = MAX(step_wall_ns - vsync_wait_ns, thread_cpu_ns);
		get_adpf_session().report_frame(work_start_ns, active_work_wall_ns, step_wall_ns, actual_gpu_ns);
	}
#endif
	if (should_terminate) {
		_terminate(env, false);
	}

	return should_swap_buffers;
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_dispatchMouseEvent(JNIEnv *env, jclass clazz, jint p_event_type, jint p_button_mask, jfloat p_x, jfloat p_y, jfloat p_delta_x, jfloat p_delta_y, jboolean p_double_click, jboolean p_source_mouse_relative, jfloat p_pressure, jfloat p_tilt_x, jfloat p_tilt_y) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	input_handler->process_mouse_event(p_event_type, p_button_mask, Point2(p_x, p_y), Vector2(p_delta_x, p_delta_y), p_double_click, p_source_mouse_relative, p_pressure, Vector2(p_tilt_x, p_tilt_y));
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_dispatchTouchEvent(JNIEnv *env, jclass clazz, jint ev, jint pointer, jint pointer_count, jfloatArray position, jboolean p_double_tap) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	Vector<AndroidInputHandler::TouchPos> points;
	for (int i = 0; i < pointer_count; i++) {
		jfloat p[6];
		env->GetFloatArrayRegion(position, i * 6, 6, p);
		AndroidInputHandler::TouchPos tp;
		tp.id = (int)p[0];
		tp.pos = Point2(p[1], p[2]);
		tp.pressure = p[3];
		tp.tilt = Vector2(p[4], p[5]);
		points.push_back(tp);
	}

	input_handler->process_touch_event(ev, pointer, points, p_double_tap);
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_magnify(JNIEnv *env, jclass clazz, jfloat p_x, jfloat p_y, jfloat p_factor) {
	if (step.get() <= STEP_SETUP) {
		return;
	}
	input_handler->process_magnify(Point2(p_x, p_y), p_factor);
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_pan(JNIEnv *env, jclass clazz, jfloat p_x, jfloat p_y, jfloat p_delta_x, jfloat p_delta_y) {
	if (step.get() <= STEP_SETUP) {
		return;
	}
	input_handler->process_pan(Point2(p_x, p_y), Vector2(p_delta_x, p_delta_y));
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_joybutton(JNIEnv *env, jclass clazz, jint p_device, jint p_button, jboolean p_pressed) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	AndroidInputHandler::JoypadEvent jevent;
	jevent.device = p_device;
	jevent.type = AndroidInputHandler::JOY_EVENT_BUTTON;
	jevent.index = p_button;
	jevent.pressed = p_pressed;

	input_handler->process_joy_event(jevent);
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_joyaxis(JNIEnv *env, jclass clazz, jint p_device, jint p_axis, jfloat p_value) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	AndroidInputHandler::JoypadEvent jevent;
	jevent.device = p_device;
	jevent.type = AndroidInputHandler::JOY_EVENT_AXIS;
	jevent.index = p_axis;
	jevent.value = p_value;

	input_handler->process_joy_event(jevent);
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_joyhat(JNIEnv *env, jclass clazz, jint p_device, jint p_hat_x, jint p_hat_y) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	AndroidInputHandler::JoypadEvent jevent;
	jevent.device = p_device;
	jevent.type = AndroidInputHandler::JOY_EVENT_HAT;
	BitField<HatMask> hat = HatMask::CENTER;
	if (p_hat_x != 0) {
		if (p_hat_x < 0) {
			hat.set_flag(HatMask::LEFT);
		} else {
			hat.set_flag(HatMask::RIGHT);
		}
	}
	if (p_hat_y != 0) {
		if (p_hat_y < 0) {
			hat.set_flag(HatMask::UP);
		} else {
			hat.set_flag(HatMask::DOWN);
		}
	}
	jevent.hat = hat;

	input_handler->process_joy_event(jevent);
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_joyconnectionchanged(JNIEnv *env, jclass clazz, jint p_device, jboolean p_connected, jstring p_name) {
	if (os_android) {
		String name = jstring_to_string(p_name, env);
		Input *input = Input::get_singleton();
		if (input) {
			input->joy_connection_changed(p_device, p_connected, name);
		}
	}
}

// Called on the UI thread
JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_key(JNIEnv *env, jclass clazz, jint p_physical_keycode, jint p_unicode, jint p_key_label, jboolean p_pressed, jboolean p_echo) {
	if (step.get() <= STEP_SETUP) {
		return;
	}
	input_handler->process_key_event(p_physical_keycode, p_unicode, p_key_label, p_pressed, p_echo);
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_accelerometer(JNIEnv *env, jclass clazz, jfloat x, jfloat y, jfloat z) {
	accelerometer = Vector3(x, y, z);
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_gravity(JNIEnv *env, jclass clazz, jfloat x, jfloat y, jfloat z) {
	gravity = Vector3(x, y, z);
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_magnetometer(JNIEnv *env, jclass clazz, jfloat x, jfloat y, jfloat z) {
	magnetometer = Vector3(x, y, z);
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_gyroscope(JNIEnv *env, jclass clazz, jfloat x, jfloat y, jfloat z) {
	gyroscope = Vector3(x, y, z);
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_focusin(JNIEnv *env, jclass clazz) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	os_android->main_loop_focusin();
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_focusout(JNIEnv *env, jclass clazz) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	os_android->main_loop_focusout();
}

JNIEXPORT jstring JNICALL Java_org_godotengine_godot_GodotLib_getGlobal(JNIEnv *env, jclass clazz, jstring path) {
	String js = jstring_to_string(path, env);

	Variant setting_with_override = GLOBAL_GET(js);
	String setting_value = (setting_with_override.get_type() == Variant::NIL) ? "" : setting_with_override;
	return env->NewStringUTF(setting_value.utf8().get_data());
}

JNIEXPORT jobjectArray JNICALL Java_org_godotengine_godot_GodotLib_getRendererInfo(JNIEnv *env, jclass clazz, jboolean p_vulkan_requirements_met) {
	String rendering_driver_original = RenderingServer::get_singleton()->get_current_rendering_driver_name();
	String rendering_driver_chosen = rendering_driver_original;
	String rendering_method = RenderingServer::get_singleton()->get_current_rendering_method();

#ifdef VULKAN_ENABLED
	if (rendering_driver_original == "vulkan" && !DisplayServerAndroid::check_vulkan_global_context(p_vulkan_requirements_met)) {
		// The Android display server only gets created after this step, so a static check must be used to check for Vulkan
		// availability instead. If the check fails, it'll fall back to OpenGL3 accordingly if the relevant project setting
		// is enabled. The Vulkan context created by this check will be reused by the DisplayServer afterwards.
		rendering_driver_chosen = RenderingServer::get_singleton()->get_current_rendering_driver_name();
		rendering_method = RenderingServer::get_singleton()->get_current_rendering_method();
	}
#ifndef XR_DISABLED
	// When running in XR mode, vulkan initialization must be done by the XR module, so we ensure that the vulkan
	// global context is reset.
	// Note: This is temporary workaround to address https://github.com/godotengine/godot/issues/115924
	// A proper fix involves updating the Android init flow so that DisplayServerAndroid can update the Android surface
	// type (vulkan or opengl) after it's initialized.
	bool xr_enabled = false;
	if (XRServer::get_xr_mode() == XRServer::XRMODE_DEFAULT) {
		xr_enabled = GLOBAL_GET_CACHED(bool, "xr/shaders/enabled");
	} else {
		xr_enabled = XRServer::get_xr_mode() == XRServer::XRMODE_ON;
	}
	if (xr_enabled) {
		DisplayServerAndroid::free_vulkan_global_context();
	}
#endif // XR_DISABLED
#endif

	String rendering_driver_source = rendering_source_to_string(OS::get_singleton()->get_current_rendering_driver_name_source());
	String rendering_method_source = rendering_source_to_string(OS::get_singleton()->get_current_rendering_method_source());

	jobjectArray result = env->NewObjectArray(5, jni_find_class(env, "java/lang/String"), nullptr);
	env->SetObjectArrayElement(result, 0, env->NewStringUTF(rendering_driver_chosen.utf8().get_data()));
	env->SetObjectArrayElement(result, 1, env->NewStringUTF(rendering_driver_original.utf8().get_data()));
	env->SetObjectArrayElement(result, 2, env->NewStringUTF(rendering_method.utf8().get_data()));
	env->SetObjectArrayElement(result, 3, env->NewStringUTF(rendering_driver_source.utf8().get_data()));
	env->SetObjectArrayElement(result, 4, env->NewStringUTF(rendering_method_source.utf8().get_data()));

	return result;
}

JNIEXPORT jstring JNICALL Java_org_godotengine_godot_GodotLib_getEditorSetting(JNIEnv *env, jclass clazz, jstring p_setting_key) {
	String editor_setting_value = "";
#ifdef TOOLS_ENABLED
	if (EditorSettings::get_singleton() != nullptr) {
		String godot_setting_key = jstring_to_string(p_setting_key, env);
		Variant editor_setting = EDITOR_GET(godot_setting_key);
		editor_setting_value = (editor_setting.get_type() == Variant::NIL) ? "" : editor_setting;
	}
#else
	WARN_PRINT("Access to the Editor Settings in only available on Editor builds");
#endif

	return env->NewStringUTF(editor_setting_value.utf8().get_data());
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_setEditorSetting(JNIEnv *env, jclass clazz, jstring p_key, jobject p_data) {
#ifdef TOOLS_ENABLED
	if (EditorSettings::get_singleton() != nullptr) {
		String key = jstring_to_string(p_key, env);
		Variant data = _jobject_to_variant(env, p_data);
		EditorSettings::get_singleton()->set(key, data);
	}
#else
	WARN_PRINT("Access to the Editor Settings in only available on Editor builds");
#endif
}

JNIEXPORT jobject JNICALL Java_org_godotengine_godot_GodotLib_getEditorProjectMetadata(JNIEnv *env, jclass clazz, jstring p_section, jstring p_key, jobject p_default_value) {
	jvalue result;

#ifdef TOOLS_ENABLED
	if (EditorSettings::get_singleton() != nullptr) {
		String section = jstring_to_string(p_section, env);
		String key = jstring_to_string(p_key, env);
		Variant default_value = _jobject_to_variant(env, p_default_value);
		Variant data = EditorSettings::get_singleton()->get_project_metadata(section, key, default_value);
		result.l = _variant_to_jobject(env, data.get_type(), &data);
	}
#else
	WARN_PRINT("Access to the Editor Settings Project Metadata is only available on Editor builds");
#endif

	return result.l;
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_setEditorProjectMetadata(JNIEnv *env, jclass clazz, jstring p_section, jstring p_key, jobject p_data) {
#ifdef TOOLS_ENABLED
	if (EditorSettings::get_singleton() != nullptr) {
		String section = jstring_to_string(p_section, env);
		String key = jstring_to_string(p_key, env);
		Variant data = _jobject_to_variant(env, p_data);
		EditorSettings::get_singleton()->set_project_metadata(section, key, data);
	}
#else
	WARN_PRINT("Access to the Editor Settings Project Metadata is only available on Editor builds");
#endif
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_onNightModeChanged(JNIEnv *env, jclass clazz) {
	DisplayServerAndroid *ds = (DisplayServerAndroid *)DisplayServer::get_singleton();
	if (ds) {
		ds->emit_system_theme_changed();
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_hardwareKeyboardConnected(JNIEnv *env, jclass clazz, jboolean p_connected) {
	DisplayServerAndroid *ds = (DisplayServerAndroid *)DisplayServer::get_singleton();
	if (ds) {
		ds->emit_hardware_keyboard_connection_changed(p_connected);
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_filePickerCallback(JNIEnv *env, jclass clazz, jboolean p_ok, jobjectArray p_selected_paths) {
	DisplayServerAndroid *ds = (DisplayServerAndroid *)DisplayServer::get_singleton();
	if (ds) {
		Vector<String> selected_paths;

		jint length = env->GetArrayLength(p_selected_paths);
		for (jint i = 0; i < length; ++i) {
			jstring java_string = (jstring)env->GetObjectArrayElement(p_selected_paths, i);
			String path = jstring_to_string(java_string, env);
			selected_paths.push_back(path);
			env->DeleteLocalRef(java_string);
		}
		ds->emit_file_picker_callback(p_ok, selected_paths);
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_requestPermissionResult(JNIEnv *env, jclass clazz, jstring p_permission, jboolean p_result) {
	String permission = jstring_to_string(p_permission, env);
	if (permission == "android.permission.RECORD_AUDIO" && p_result) {
		AudioServer::get_singleton()->set_input_device_active(true);
	}

	if (os_android->get_main_loop()) {
		os_android->get_main_loop()->emit_signal(SNAME("on_request_permissions_result"), permission, p_result == JNI_TRUE);
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_onRendererResumed(JNIEnv *env, jclass clazz) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	// We force redraw to ensure we render at least once when resuming the app.
	Main::force_redraw();
	CameraServer *camera_server = CameraServer::get_singleton();
	if (camera_server) {
		camera_server->handle_application_resume();
	}
	if (DisplayServerAndroid *dsa = Object::cast_to<DisplayServerAndroid>(DisplayServer::get_singleton())) {
		dsa->notify_application_resumed();
	}
	if (os_android->get_main_loop()) {
		os_android->get_main_loop()->notification(MainLoop::NOTIFICATION_APPLICATION_RESUMED);
	}
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_onRendererPaused(JNIEnv *env, jclass clazz) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	CameraServer *camera_server = CameraServer::get_singleton();
	if (camera_server) {
		camera_server->handle_application_pause();
	}

	if (os_android->get_main_loop()) {
		os_android->get_main_loop()->notification(MainLoop::NOTIFICATION_APPLICATION_PAUSED);
	}

	if (DisplayServerAndroid *dsa = Object::cast_to<DisplayServerAndroid>(DisplayServer::get_singleton())) {
		dsa->notify_application_paused();
	}

#ifdef ANDROID_ENABLED
	// Flush deferred VkPipelineCache on app background (off live gameplay frames).
	if (RenderingDevice *rd = RenderingDevice::get_singleton()) {
		rd->update_pipeline_cache(false, true);
	}
#endif
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_onOrientationChange(JNIEnv *env, jclass clazz, jint p_orientation) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	CameraServer *camera_server = CameraServer::get_singleton();
	if (camera_server) {
		camera_server->handle_display_rotation_change(p_orientation);
	}

	DisplayServer *display_server = DisplayServer::get_singleton();
	if (display_server) {
		display_server->emit_signal("orientation_changed", p_orientation);
	}
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_shouldDispatchInputToRenderThread(JNIEnv *env, jclass clazz) {
	Input *input = Input::get_singleton();
	if (input) {
		return !input->is_agile_input_event_flushing();
	}
	return false;
}

JNIEXPORT jstring JNICALL Java_org_godotengine_godot_GodotLib_getProjectResourceDir(JNIEnv *env, jclass clazz) {
	const String resource_dir = OS::get_singleton()->get_resource_dir();
	return env->NewStringUTF(resource_dir.utf8().get_data());
}
JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_isEditorHint(JNIEnv *env, jclass clazz) {
	Engine *engine = Engine::get_singleton();
	if (engine) {
		return engine->is_editor_hint();
	}
	return false;
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_isProjectManagerHint(JNIEnv *env, jclass clazz) {
	Engine *engine = Engine::get_singleton();
	if (engine) {
		return engine->is_project_manager_hint();
	}
	return false;
}

JNIEXPORT jboolean JNICALL Java_org_godotengine_godot_GodotLib_hasFeature(JNIEnv *env, jclass clazz, jstring p_feature) {
	OS *os = OS::get_singleton();
	if (os) {
		String feature = jstring_to_string(p_feature, env);
		return os->has_feature(feature);
	}
	return false;
}

JNIEXPORT void JNICALL Java_org_godotengine_godot_GodotLib_onPictureInPictureModeChanged(JNIEnv *env, jclass clazz, jboolean p_is_in_picture_in_picture_mode) {
	if (step.get() <= STEP_SETUP) {
		return;
	}

	if (os_android->get_main_loop()) {
		if (p_is_in_picture_in_picture_mode) {
			os_android->get_main_loop()->notification(MainLoop::NOTIFICATION_APPLICATION_PIP_MODE_ENTERED);
		} else {
			os_android->get_main_loop()->notification(MainLoop::NOTIFICATION_APPLICATION_PIP_MODE_EXITED);
		}
	}
}
}
