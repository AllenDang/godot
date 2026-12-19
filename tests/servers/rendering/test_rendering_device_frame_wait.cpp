/**************************************************************************/
/*  test_rendering_device_frame_wait.cpp                                  */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_rendering_device_frame_wait)

#include "core/extension/gdextension_qualification_internal.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "core/os/thread.h"
#include "servers/rendering/renderer_compositor.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server_default.h"
#include "tests/servers/rendering/transfer_test_driver_base.h"
#ifdef MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED
#include "modules/skinned_mesh_capture_tests/skinned_mesh_capture_test_image_collector.h"
#include "modules/skinned_mesh_capture_tests/skinned_mesh_capture_test_readback_collector.h"
#endif

class TestFrameWaitAccess {
public:
	struct FrameErrors {
		uint32_t count = 0;
		static void capture(void *p_data, const char *, const char *, int, const char *, const char *, bool, ErrorHandlerType p_type) {
			if (p_type == ERR_HANDLER_ERROR) {
				++static_cast<FrameErrors *>(p_data)->count;
			}
		}
		ErrorHandlerList handler{ &FrameErrors::capture, this };
		FrameErrors() { add_error_handler(&handler); }
		~FrameErrors() { remove_error_handler(&handler); }
	};
	static inline uint32_t pending_draw_callbacks = 0;
	static void pending_frame_drawn() { ++pending_draw_callbacks; }
	static void busy_ordinary_advance_retries_same_slot(bool p_server_draw = false, uint32_t p_failure = 0) {
		auto *server = p_server_draw ? Object::cast_to<RenderingServerDefault>(RenderingServer::get_singleton()) : nullptr;
		auto *compositor = p_server_draw ? RendererCompositor::get_singleton() : nullptr;
		if (p_server_draw) {
			REQUIRE(server != nullptr);
			REQUIRE(compositor != nullptr);
			REQUIRE(RenderingDevice::get_singleton() == nullptr);
			if (!server || !compositor || RenderingDevice::get_singleton()) {
				return;
			}
			server->sync();
		}
		// Feed original RD frame paths distinct observations; this fixture does
		// not certify a native dispatch or replace the separate Metal witness.
		struct BusyDriver : TransferTestDriverBase {
			LocalVector<uint64_t> waited, recycled;
			bool ready = false, native_failure = false;
			uint32_t begins = 0, resets = 0, submissions = 0;
			bool native_call_observation_supported() const override { return true; }
			FencePollResult native_call_wait(uint64_t serial) override {
				waited.push_back(serial);
				FencePollResult result;
				if (native_failure) {
					result.native_error = true;
					result.native_code = 77;
					return result;
				}
				if (ready) {
					result.completed = true;
					result.completed_serial = serial;
				}
				return result;
			}
			Error native_call_recycle_wait(uint64_t serial) override {
				recycled.push_back(serial);
				return OK;
			}
			Error fence_wait(FenceID) override { return OK; }
			bool command_pool_reset(CommandPoolID) override {
				++resets;
				return true;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begins; }
			void command_buffer_end(CommandBufferID) override {}
			void end_segment() override {}
			Error command_queue_execute_and_present(CommandQueueID, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
				++submissions;
				QueueCallReport report;
				report.issued = true;
				record_queue_call_report(report);
				return OK;
			}
		} driver;
		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = p_server_draw;
		device.frames.resize(2);
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		for (uint32_t i = 0; i < 2; ++i) {
			auto &frame = device.frames[i];
			frame.fence_signaled = frame.primary_command_buffer_begun = true;
			frame.command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			frame.fence = RenderingDeviceDriver::FenceID(41 + i);
			RenderingDeviceDriver::QueueCallReport report;
			RenderingDeviceDriver::NativeCallFact fact;
			fact.serial = fact.completion_serial = 17 + i;
			report.calls.push_back(fact);
			frame.chain_reports.push_back(report);
		}
		FrameErrors errors;
		ERR_PRINT_OFF;
		device.swap_buffers(false);
		ERR_PRINT_ON;
		CHECK(errors.count == 0); // Healthy early Busy is not a rendering error.
		CHECK(device.frame == 1);
		CHECK(device.frame_wait_error == OK); // Early native Busy has no fence error.
		CHECK(device.qualification_frame_advance_pending);
		CHECK(device.has_pending_ordinary_frame_advance() == p_server_draw);
		CHECK_FALSE(device.has_pending_production_frame_maintenance());
		CHECK(device.buffer_clear(RID(), 0, 4) == ERR_BUSY);
		const uint64_t compositor_frame = compositor ? compositor->get_frame_number() : 0;
		if (p_server_draw) {
			pending_draw_callbacks = 0;
			server->request_frame_drawn_callback(callable_mp_static(&TestFrameWaitAccess::pending_frame_drawn));
			if (p_failure == 1) {
				device.frame_issue_error = FAILED;
			} else if (p_failure == 2) {
				device.frame_wait_error = FAILED;
			} else if (p_failure == 3) {
				driver.native_failure = true;
			}
		}
		errors.count = 0;
		ERR_PRINT_OFF;
		if (p_server_draw) {
			server->draw(false, 0.01);
		} else {
			device.swap_buffers(false);
		}
		ERR_PRINT_ON;
		if (p_failure) {
			CHECK(errors.count > 0); // A real error remains observable.
		} else {
			CHECK(errors.count == 0);
		}
		if (p_server_draw) {
			CHECK(pending_draw_callbacks == 0);
			CHECK(compositor->get_frame_number() == compositor_frame);
			CHECK(server->has_changed());
		}
		if (p_failure) {
			CHECK(device.frame == 1);
			CHECK(device.qualification_frame_advance_pending);
			CHECK(driver.begins == 0);
			CHECK(driver.resets == 0);
			CHECK(driver.submissions == 0);
			if (p_failure == 1) {
				CHECK(device.frame_issue_error == FAILED);
			} else if (p_failure == 2) {
				CHECK(device.frame_wait_error == FAILED);
			} else {
				CHECK(device.frame_wait_native_code_valid);
				CHECK(device.frame_wait_native_code == 77);
			}
			CHECK_FALSE(device.has_pending_ordinary_frame_advance());
			// Restore only the controlled driver failure to drain the registered
			// callback normally before this fixture's RD singleton is destroyed.
			device.frame_issue_error = device.frame_wait_error = OK;
			device.frame_wait_native_code_valid = false;
			driver.native_failure = false;
		}
		CHECK(device.frame == 1);
		if (!p_failure) {
			CHECK(driver.waited.size() == 2);
			if (driver.waited.size() == 2) {
				CHECK(driver.waited[0] == 18);
				CHECK(driver.waited[1] == 18);
			}
		}
		CHECK_FALSE(device.frames[1].chain_reports[0].calls[0].source_owner_returned);
		CHECK(device.get_frames_drawn() == 0);
		CHECK(driver.recycled.is_empty());
		driver.ready = true;
		if (p_server_draw) {
			server->draw(false, 0.01);
			CHECK(pending_draw_callbacks == 1);
			CHECK(compositor->get_frame_number() == compositor_frame + 1);
		} else {
			device.swap_buffers(false);
		}
		CHECK(device.frame == 1);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device._recording_error() == OK);
		CHECK_FALSE(device.has_pending_ordinary_frame_advance());
		CHECK(device.frames[1].chain_reports[0].calls[0].source_owner_returned);
		CHECK(device.get_frames_drawn() == 1);
		CHECK(driver.begins == 1);
		CHECK(driver.resets == 1);
		CHECK(driver.submissions == 0);
		REQUIRE(driver.recycled.size() == 1);
		if (driver.recycled.size() == 1) {
			CHECK(driver.recycled[0] == 18);
		}
		device.swap_buffers(false);
		CHECK(device.frame == 0);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device.get_frames_drawn() == 2);
		CHECK(driver.begins == 2);
		CHECK(driver.resets == 2);
		CHECK(driver.submissions == 1);
		REQUIRE(driver.recycled.size() == 2);
		if (driver.recycled.size() == 2) {
			CHECK(driver.recycled[1] == 17);
		}
		device.frames.clear();
		device.driver = nullptr;
	}
	static void ordinary_fence_busy_reports_error() {
		struct Driver : TransferTestDriverBase {
			Error wait_error = ERR_BUSY;
			uint32_t waits = 0, resets = 0;
			Error fence_wait(FenceID) override {
				++waits;
				return wait_error;
			}
			bool command_pool_reset(CommandPoolID) override {
				++resets;
				return true;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override {}
			void command_buffer_end(CommandBufferID) override {}
			void end_segment() override {}
		} driver;
		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.frames.resize(2);
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		device.frames[0].command_buffer = RenderingDeviceDriver::CommandBufferID(31);
		device.frames[1].command_buffer = RenderingDeviceDriver::CommandBufferID(32);
		device.frames[1].fence = RenderingDeviceDriver::FenceID(41);
		// Enter the same ordinary retry state produced after a submitted frame
		// fence reports BUSY.  This keeps the fixture on _stall_for_frame and
		// avoids issuing a synthetic command queue submission.
		device.frames[1].fence_signaled = true;
		device.frame = 1;
		device.qualification_frame_advance_pending = true;
		device.frame_wait_error = ERR_BUSY;
		device.failed_wait_frame = 1;
		FrameErrors errors;
		for (uint32_t attempt = 0; attempt < 2; ++attempt) {
			errors.count = 0;
			ERR_PRINT_OFF;
			const Error begin_error = device._begin_frame(true);
			ERR_PRINT_ON;
			CHECK(begin_error == ERR_BUSY);
			CHECK(errors.count == 0);
			CHECK(device.frame_wait_error == ERR_BUSY);
			CHECK(device.failed_wait_frame == 1);
			CHECK(device.frame == 1);
			CHECK(device.qualification_frame_advance_pending);
			CHECK(driver.waits == attempt + 1);
			CHECK(driver.resets == 0);
		}
		driver.wait_error = OK;
		CHECK(device._begin_frame(true) == OK);
		CHECK(device.frame_wait_error == OK);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(driver.resets == 1);
		device.frames.clear();
		device.driver = nullptr;
	}
	static void synchronous_readback_resumes_pending_frame() {
		struct CapturedErrors {
			uint32_t count = 0;
			Vector<String> messages;
			static void capture(void *p_data, const char *, const char *, int, const char *p_error, const char *p_rationale, bool, ErrorHandlerType p_type) {
				if (p_type == ERR_HANDLER_ERROR) {
					auto *self = static_cast<CapturedErrors *>(p_data);
					++self->count;
					String msg;
					if (p_error && *p_error) {
						msg += String::utf8(p_error);
					}
					if (p_rationale && *p_rationale) {
						if (!msg.is_empty()) {
							msg += " ";
						}
						msg += String::utf8(p_rationale);
					}
					self->messages.push_back(msg);
				}
			}
			ErrorHandlerList handler{ &CapturedErrors::capture, this };
			CapturedErrors() { add_error_handler(&handler); }
			~CapturedErrors() { remove_error_handler(&handler); }
			void reset() {
				count = 0;
				messages.clear();
			}
			bool has_substring(const String &p_sub) const {
				for (const String &m : messages) {
					if (m.contains(p_sub)) {
						return true;
					}
				}
				return false;
			}
		};

		struct ReadbackDriver : TransferTestDriverBase {
			bool native_observation = false;
			bool native_ready = true;
			Error fence_wait_result = OK;
			uint32_t fence_waits = 0;
			uint32_t resets = 0;
			uint32_t begins = 0;
			uint32_t copies = 0;
			uint32_t submissions = 0;
			uint32_t freed_buffers = 0;
			uint8_t staging_bytes[4] = { 0x11, 0x22, 0x33, 0x44 };
			uint8_t tex_bytes[4] = { 0x55, 0x66, 0x77, 0x88 };

			bool native_call_observation_supported() const override { return native_observation; }
			FencePollResult native_call_wait(uint64_t serial) override {
				FencePollResult result;
				if (native_ready) {
					result.completed = true;
					result.completed_serial = serial;
				}
				return result;
			}
			Error native_call_recycle_wait(uint64_t) override { return OK; }
			Error fence_wait(FenceID) override {
				++fence_waits;
				return fence_wait_result;
			}
			bool command_pool_reset(CommandPoolID) override {
				++resets;
				return true;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begins; }
			void command_buffer_end(CommandBufferID) override {}
			void end_segment() override {}
			void command_pipeline_barrier(CommandBufferID, BitField<PipelineStageBits>, BitField<PipelineStageBits>, VectorView<MemoryAccessBarrier>, VectorView<BufferBarrier>, VectorView<TextureBarrier>, VectorView<AccelerationStructureBarrier>) override {}
			void command_copy_buffer(CommandBufferID, BufferID, BufferID, VectorView<BufferCopyRegion>) override { ++copies; }
			Error command_queue_execute_and_present(CommandQueueID, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
				++submissions;
				QueueCallReport report;
				report.issued = true;
				record_queue_call_report(report);
				return OK;
			}
			BufferID buffer_create(uint64_t, BitField<BufferUsageBits>, MemoryAllocationType, uint64_t) override { return BufferID(91); }
			uint8_t *buffer_map(BufferID) override { return staging_bytes; }
			void buffer_unmap(BufferID) override {}
			void buffer_free(BufferID) override { ++freed_buffers; }
			Vector<uint8_t> texture_get_data(TextureID, uint32_t) override {
				Vector<uint8_t> out;
				out.resize(4);
				memcpy(out.ptrw(), tex_bytes, 4);
				return out;
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.main_queue = RenderingDeviceDriver::CommandQueueID(1);
		device.present_queue = device.main_queue;
		device.frames.resize(2);
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		for (uint32_t i = 0; i < 2; ++i) {
			auto &f = device.frames[i];
			f.command_pool = RenderingDeviceDriver::CommandPoolID(21 + i);
			f.command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			f.fence = RenderingDeviceDriver::FenceID(41 + i);
			f.fence_signaled = false;
			f.primary_command_buffer_begun = false;
		}
		device.frame = 1;
		device.frames[1].fence_signaled = true;

		RenderingDevice::Buffer src_buf;
		src_buf.driver_id = RenderingDeviceDriver::BufferID(71);
		src_buf.size = 4;
		src_buf.usage = RenderingDeviceDriver::BUFFER_USAGE_VERTEX_BIT | RenderingDeviceDriver::BUFFER_USAGE_TRANSFER_FROM_BIT;
		const RID buf_rid = device.vertex_buffer_owner.make_rid(src_buf);

		RenderingDevice::Texture src_tex;
		src_tex.driver_id = RenderingDeviceDriver::TextureID(81);
		src_tex.width = 1;
		src_tex.height = 1;
		src_tex.depth = 1;
		src_tex.layers = 1;
		src_tex.mipmaps = 1;
		src_tex.usage_flags = RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice::TEXTURE_USAGE_CPU_READ_BIT;
		const RID tex_rid = device.texture_owner.make_rid(src_tex);

		CapturedErrors errors;

		// 1. Pending ordinary frame advance (post _native_disposal_maintenance ERR_BUSY)
		//    must cleanly resume _begin_frame(true) and return real buffer & texture data with 0 errors.
		device.qualification_frame_advance_pending = true;
		ERR_PRINT_OFF;
		const Vector<uint8_t> buf_data = device.buffer_get_data(buf_rid, 0, 4);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device._recording_error() == OK);
		CHECK(driver.copies == 1);
		CHECK(driver.submissions == 1);
		CHECK(driver.fence_waits == 2);
		CHECK(driver.freed_buffers == 1);
		REQUIRE(buf_data.size() == 4);
		CHECK(buf_data[0] == 0x11);
		CHECK(buf_data[1] == 0x22);
		CHECK(buf_data[2] == 0x33);
		CHECK(buf_data[3] == 0x44);

		// Same resumption path for texture_get_data().
		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		const Vector<uint8_t> tex_data = device.texture_get_data(tex_rid, 0);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device._recording_error() == OK);
		REQUIRE(tex_data.size() == 4);
		CHECK(tex_data[0] == 0x55);
		CHECK(tex_data[1] == 0x66);
		CHECK(tex_data[2] == 0x77);
		CHECK(tex_data[3] == 0x88);

		// 2. Transient non-fatal busy during _begin_frame(true) must emit an accurate
		//    non-fence busy diagnostic (never "A frame fence wait failed").
		driver.native_observation = true;
		driver.native_ready = false;
		RenderingDeviceDriver::QueueCallReport report;
		RenderingDeviceDriver::NativeCallFact fact;
		fact.serial = fact.completion_serial = 19;
		report.calls.push_back(fact);
		device.frames[1].chain_reports.clear();
		device.frames[1].chain_reports.push_back(report);
		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		CHECK(device.texture_get_data(tex_rid, 0).is_empty());
		ERR_PRINT_ON;
		CHECK(errors.count == 2);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));
		CHECK(device.qualification_frame_advance_pending);
		CHECK(device.frame_wait_error == OK);
		CHECK(device.frame_issue_error == OK);
		CHECK_FALSE(device.frame_wait_native_code_valid);

		// Transient production-owned native_disposal_active busy before _begin_frame(true).
		driver.native_observation = false;
		device.frames[1].chain_reports.clear();
		device.qualification_frame_advance_pending = false;
		device.native_disposal_active = true;
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.production_owner = reinterpret_cast<const GDExtensionDeviceExit::ProductionRequest *>(uintptr_t(0x1));
		const uint32_t resets_before_disposal = driver.resets;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		ERR_PRINT_ON;
		CHECK(driver.resets == resets_before_disposal);
		CHECK(errors.count == 1);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));
		device.native_disposal_continuation = {};
		device.native_disposal_active = false;

		// 3a. Pre-existing genuine fence wait failure must STILL fail closed with the fence error
		//     without attempting _begin_frame(true).
		device.qualification_frame_advance_pending = true;
		device.frame_wait_error = ERR_TIMEOUT;
		const uint32_t resets_before_fatal = driver.resets;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		CHECK(device.texture_get_data(tex_rid, 0).is_empty());
		ERR_PRINT_ON;
		CHECK(driver.resets == resets_before_fatal);
		CHECK(errors.count == 2);
		CHECK(errors.has_substring("A frame fence wait failed; readback recording is suspended."));
		CHECK(device.qualification_frame_advance_pending);

		// 3b. Genuine fence wait failure occurring DURING _begin_frame(true) must STILL fail closed
		//     with the fence error and record frame_wait_error.
		device.frame_wait_error = OK;
		device.frame_wait_native_code_valid = false;
		device.frames[1].fence_signaled = true;
		driver.fence_wait_result = ERR_TIMEOUT;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		ERR_PRINT_ON;
		CHECK(errors.count == 1);
		CHECK(errors.has_substring("A frame fence wait failed; readback recording is suspended."));
		CHECK(device.frame_wait_error == ERR_TIMEOUT);
		CHECK(device.qualification_frame_advance_pending);

		// Teardown: clean up mock RIDs and detach fake driver.
		device.vertex_buffer_owner.free(buf_rid);
		device.texture_owner.free(tex_rid);
		device.frames.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
	static void synchronous_readback_bug110_gaps() {
		struct CapturedErrors {
			uint32_t count = 0;
			Vector<String> messages;
			static void capture(void *p_data, const char *, const char *, int, const char *p_error, const char *p_rationale, bool, ErrorHandlerType p_type) {
				if (p_type == ERR_HANDLER_ERROR) {
					auto *self = static_cast<CapturedErrors *>(p_data);
					++self->count;
					String msg;
					if (p_error && *p_error) {
						msg += String::utf8(p_error);
					}
					if (p_rationale && *p_rationale) {
						if (!msg.is_empty()) {
							msg += " ";
						}
						msg += String::utf8(p_rationale);
					}
					self->messages.push_back(msg);
				}
			}
			ErrorHandlerList handler{ &CapturedErrors::capture, this };
			CapturedErrors() { add_error_handler(&handler); }
			~CapturedErrors() { remove_error_handler(&handler); }
			void reset() {
				count = 0;
				messages.clear();
			}
			bool has_substring(const String &p_sub) const {
				for (const String &m : messages) {
					if (m.contains(p_sub)) {
						return true;
					}
				}
				return false;
			}
		};

		struct Bug110Driver : TransferTestDriverBase {
			bool native_observation = false;
			Error end_segment_result = OK;
			uint32_t end_segment_calls = 0;
			uint32_t fence_waits = 0;
			uint32_t resets = 0;
			uint32_t begins = 0;
			uint32_t copies = 0;
			uint32_t submissions = 0;
			uint32_t freed_buffers = 0;
			uint8_t staging_bytes[4] = { 0xA1, 0xB2, 0xC3, 0xD4 };
			uint8_t tex_bytes[4] = { 0x1A, 0x2B, 0x3C, 0x4D };

			bool native_call_observation_supported() const override { return native_observation; }
			bool native_issue_bound(NativeIssueKind, uint32_t, uint32_t &r_bound) const override {
				r_bound = 1;
				return true;
			}
			Error fence_wait(FenceID) override {
				++fence_waits;
				return OK;
			}
			bool command_pool_reset(CommandPoolID) override {
				++resets;
				return true;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begins; }
			void command_buffer_end(CommandBufferID) override {}
			void end_segment() override {}
			Error end_segment_checked(bool) override {
				++end_segment_calls;
				return end_segment_result;
			}
			void command_pipeline_barrier(CommandBufferID, BitField<PipelineStageBits>, BitField<PipelineStageBits>, VectorView<MemoryAccessBarrier>, VectorView<BufferBarrier>, VectorView<TextureBarrier>, VectorView<AccelerationStructureBarrier>) override {}
			void command_copy_buffer(CommandBufferID, BufferID, BufferID, VectorView<BufferCopyRegion>) override { ++copies; }
			Error command_queue_execute_and_present(CommandQueueID, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
				++submissions;
				QueueCallReport report;
				report.issued = true;
				record_queue_call_report(report);
				return OK;
			}
			BufferID buffer_create(uint64_t, BitField<BufferUsageBits>, MemoryAllocationType, uint64_t) override { return BufferID(95); }
			uint64_t buffer_get_allocation_size(BufferID) override { return 16; }
			uint8_t *buffer_map(BufferID) override { return staging_bytes; }
			void buffer_unmap(BufferID) override {}
			void buffer_free(BufferID) override { ++freed_buffers; }
			bool has_feature(Features) override { return false; }
			uint64_t limit_get(Limit) override { return 1024; }
			Vector<uint8_t> texture_get_data(TextureID, uint32_t) override {
				Vector<uint8_t> out;
				out.resize(4);
				memcpy(out.ptrw(), tex_bytes, 4);
				return out;
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.main_queue = RenderingDeviceDriver::CommandQueueID(1);
		device.present_queue = device.main_queue;
		device.frames.resize(2);
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		for (uint32_t i = 0; i < 2; ++i) {
			auto &f = device.frames[i];
			f.command_pool = RenderingDeviceDriver::CommandPoolID(21 + i);
			f.command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			f.fence = RenderingDeviceDriver::FenceID(41 + i);
			f.fence_signaled = false;
			f.primary_command_buffer_begun = false;
		}

		RenderingDevice::Buffer src_buf;
		src_buf.driver_id = RenderingDeviceDriver::BufferID(71);
		src_buf.size = 4;
		src_buf.usage = RenderingDeviceDriver::BUFFER_USAGE_VERTEX_BIT | RenderingDeviceDriver::BUFFER_USAGE_TRANSFER_FROM_BIT;
		const RID buf_rid = device.vertex_buffer_owner.make_rid(src_buf);

		RenderingDevice::Texture src_tex;
		src_tex.driver_id = RenderingDeviceDriver::TextureID(81);
		src_tex.width = 1;
		src_tex.height = 1;
		src_tex.depth = 1;
		src_tex.layers = 1;
		src_tex.mipmaps = 1;
		src_tex.usage_flags = RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RenderingDevice::TEXTURE_USAGE_CPU_READ_BIT;
		const RID tex_rid = device.texture_owner.make_rid(src_tex);

		CapturedErrors errors;

		// Gap 1: Ordinary (non-production, non-selected) native_disposal_active continuation
		// must be completed by _prepare_synchronous_readback() so buffer_get_data() succeeds.
		device.frame = 1;
		device.frames[1].fence_signaled = false;
		device.qualification_frame_advance_pending = true;
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.serial = 1;
		device.native_disposal_continuation.phase = 4;
		device.native_disposal_continuation.target = 1;
		device.native_disposal_active = true;
		errors.reset();
		ERR_PRINT_OFF;
		const Vector<uint8_t> gap1_data = device.buffer_get_data(buf_rid, 0, 4);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK_FALSE(device.native_disposal_active);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device._recording_error() == OK);
		REQUIRE(gap1_data.size() == 4);
		CHECK(gap1_data[0] == 0xA1);
		CHECK(gap1_data[1] == 0xB2);
		CHECK(gap1_data[2] == 0xC3);
		CHECK(gap1_data[3] == 0xD4);

		// Gap 2a: Closed qualification graph without qualification_frame_advance_pending
		// must synchronously finish (_end_frame(false) -> _execute_frame(false) -> rotate -> _begin_frame(true)).
		device.frame = 0;
		device.frames[0].primary_command_buffer_begun = true;
		device.frames[0].fence_signaled = false;
		device.frames[0].qualification_graph_closed = true;
		device.frames[0].qualification_segment_closed = false;
		device.frames[1].fence_signaled = true;
		device.qualification_frame_advance_pending = false;
		device.native_disposal_active = false;
		const uint32_t end_seg_before = driver.end_segment_calls;
		const uint32_t sub_before = driver.submissions;
		errors.reset();
		ERR_PRINT_OFF;
		const Vector<uint8_t> gap2_buf = device.buffer_get_data(buf_rid, 0, 4);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(device.frame == 1);
		CHECK_FALSE(device.frames[1].qualification_graph_closed);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(device._recording_error() == OK);
		CHECK(driver.end_segment_calls > end_seg_before);
		CHECK(driver.submissions >= sub_before + 2); // 1 for closed frame 0 + 1 for readback flush
		REQUIRE(gap2_buf.size() == 4);
		CHECK(gap2_buf[0] == 0xA1);
		CHECK(gap2_buf[3] == 0xD4);

		// Gap 2b: Same closed-graph resumption for texture_get_data().
		device.frames[1].primary_command_buffer_begun = true;
		device.frames[1].fence_signaled = false;
		device.frames[1].qualification_graph_closed = true;
		device.frames[1].qualification_segment_closed = false;
		device.frames[0].fence_signaled = true;
		errors.reset();
		ERR_PRINT_OFF;
		const Vector<uint8_t> gap2_tex = device.texture_get_data(tex_rid, 0);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(device.frame == 0);
		CHECK_FALSE(device.frames[0].qualification_graph_closed);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		REQUIRE(gap2_tex.size() == 4);
		CHECK(gap2_tex[0] == 0x1A);
		CHECK(gap2_tex[3] == 0x4D);

		// Gap 2c: Transient ERR_BUSY from end_segment_checked() during closed-graph flush
		// fails closed with non-fence busy diagnostic and preserves frame + closed state.
		device.frames[0].primary_command_buffer_begun = true;
		device.frames[0].fence_signaled = false;
		device.frames[0].qualification_graph_closed = true;
		device.frames[0].qualification_segment_closed = false;
		driver.end_segment_result = ERR_BUSY;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		ERR_PRINT_ON;
		CHECK(errors.count == 1);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));
		CHECK(device.frame == 0);
		CHECK(device.frames[0].qualification_graph_closed);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		driver.end_segment_result = OK;
		device.frames[0].qualification_graph_closed = false;

		// Non-theft invariants: production-owned, scene-selected, and height-selected
		// native_disposal_active continuations MUST remain fail-closed without stealing!
		// Prepare real witness & height range via RD's own factories while idle.
		RID tmp_witness_storage;
		NativeDisposalWitness scene_witness;
		REQUIRE(device._native_disposal_storage_create(16, {}, tmp_witness_storage, scene_witness) == OK);
		Ref<NativeHeightRange> height_range;
		driver.native_observation = true;
		REQUIRE(device._native_height_range_prepare(height_range) == OK);
		driver.native_observation = false;
		REQUIRE(height_range.is_valid());

		const uint32_t resets_before_owned = driver.resets;
		// (a) Production-owned continuation
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.serial = 2;
		device.native_disposal_continuation.phase = 4;
		device.native_disposal_continuation.target = 0;
		device.native_disposal_continuation.production_owner = reinterpret_cast<const GDExtensionDeviceExit::ProductionRequest *>(uintptr_t(0x1));
		device.native_disposal_active = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		CHECK(device.texture_get_data(tex_rid, 0).is_empty());
		ERR_PRINT_ON;
		CHECK(device.native_disposal_active);
		CHECK(driver.resets == resets_before_owned);
		CHECK(errors.count == 2);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));

		// (b) Scene-selected continuation
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.serial = 3;
		device.native_disposal_continuation.phase = 4;
		device.native_disposal_continuation.target = 0;
		device.native_disposal_continuation.scene_selection = scene_witness;
		device.native_disposal_active = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		ERR_PRINT_ON;
		CHECK(device.native_disposal_active);
		CHECK(driver.resets == resets_before_owned);
		CHECK(errors.count == 1);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));

		// (c) Height-selected continuation
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.serial = 4;
		device.native_disposal_continuation.phase = 4;
		device.native_disposal_continuation.target = 0;
		device.native_disposal_continuation.height_selection = height_range;
		device.native_disposal_active = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK(device.buffer_get_data(buf_rid, 0, 4).is_empty());
		ERR_PRINT_ON;
		CHECK(device.native_disposal_active);
		CHECK(driver.resets == resets_before_owned);
		CHECK(errors.count == 1);
		CHECK_FALSE(errors.has_substring("frame fence wait failed"));
		CHECK(errors.has_substring("temporarily busy"));

		// Teardown
		device.native_disposal_continuation = {};
		device.native_disposal_active = false;
		device.native_height_ranges.clear();
		device.storage_buffer_owner.free(tmp_witness_storage);
		device.vertex_buffer_owner.free(buf_rid);
		device.texture_owner.free(tex_rid);
		device.frames.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
	static void bug115_blocking_stall_and_resource_creation() {
		struct CapturedErrors {
			uint32_t count = 0;
			Vector<String> messages;
			static void capture(void *p_data, const char *, const char *, int, const char *p_error, const char *p_rationale, bool, ErrorHandlerType p_type) {
				if (p_type == ERR_HANDLER_ERROR) {
					auto *self = static_cast<CapturedErrors *>(p_data);
					++self->count;
					String msg;
					if (p_error && *p_error) {
						msg += String::utf8(p_error);
					}
					if (p_rationale && *p_rationale) {
						if (!msg.is_empty()) {
							msg += " ";
						}
						msg += String::utf8(p_rationale);
					}
					self->messages.push_back(msg);
				}
			}
			ErrorHandlerList handler{ &CapturedErrors::capture, this };
			CapturedErrors() { add_error_handler(&handler); }
			~CapturedErrors() { remove_error_handler(&handler); }
			void reset() {
				count = 0;
				messages.clear();
			}
			bool has_substring(const String &p_sub) const {
				for (const String &m : messages) {
					if (m.contains(p_sub)) {
						return true;
					}
				}
				return false;
			}
		};

		struct Bug115Driver : TransferTestDriverBase {
			bool hidden_completed = false;
			bool ticket_completed = false;
			uint32_t wait_calls = 0;
			uint32_t hidden_waits = 0;
			uint32_t ticket_waits = 0;
			uint32_t hidden_releases = 0;
			uint32_t fence_waits = 0;
			uint32_t resets = 0;
			uint32_t begins = 0;
			uint64_t next_buf_id = 500;
			uint32_t freed_buffers = 0;

			bool native_call_observation_supported() const override { return true; }
			Error native_call_retain(uint64_t) override { return OK; }
			Error native_call_release(uint64_t serial) override {
				if (serial == 701) {
					++hidden_releases;
				}
				return OK;
			}
			FencePollResult native_call_poll(uint64_t serial) override {
				FencePollResult out;
				out.completed_serial = serial;
				if ((serial == 701 && hidden_completed) || (serial == 702 && ticket_completed)) {
					out.completed = true;
					out.resolved_issue = IssueFact::KnownAccepted;
				}
				return out;
			}
			FencePollResult native_call_wait(uint64_t serial) override {
				++wait_calls;
				FencePollResult out;
				out.completed_serial = serial;
				if (serial == 701) {
					++hidden_waits;
					hidden_completed = true;
					out.completed = true;
					out.resolved_issue = IssueFact::KnownAccepted;
				} else if (serial == 702) {
					++ticket_waits;
					ticket_completed = true;
					out.completed = true;
					out.resolved_issue = IssueFact::KnownAccepted;
				}
				return out;
			}
			Error native_call_recycle_wait(uint64_t) override { return OK; }
			Error fence_wait(FenceID) override {
				++fence_waits;
				return OK;
			}
			bool command_pool_reset(CommandPoolID) override {
				++resets;
				return true;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begins; }
			void command_buffer_end(CommandBufferID) override {}
			void end_segment() override {}
			BufferID buffer_create(uint64_t, BitField<BufferUsageBits>, MemoryAllocationType, uint64_t) override {
				return BufferID(next_buf_id++);
			}
			uint64_t buffer_get_allocation_size(BufferID) override { return 16; }
			void buffer_free(BufferID) override { ++freed_buffers; }
			bool has_feature(Features) override { return false; }
			uint64_t limit_get(Limit) override { return 1024; }
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.main_queue = RenderingDeviceDriver::CommandQueueID(1);
		device.present_queue = device.main_queue;
		device.frames.resize(2);
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		for (uint32_t i = 0; i < 2; ++i) {
			auto &f = device.frames[i];
			f.command_pool = RenderingDeviceDriver::CommandPoolID(21 + i);
			f.command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			f.fence = RenderingDeviceDriver::FenceID(41 + i);
			f.fence_signaled = false;
			f.primary_command_buffer_begun = false;
		}
		device.frame = 1;
		device.frames[1].fence_signaled = true;

		// Attach BOTH an in-flight hidden copy-queue report (serial 701) AND an in-flight
		// qualification ticket native member (serial 702).
		RenderingDeviceDriver::QueueCallReport hidden_report;
		RenderingDeviceDriver::NativeCallFact hidden_call;
		hidden_call.serial = hidden_call.completion_serial = 701;
		hidden_call.frame_observer_owned = true;
		hidden_report.calls.push_back(hidden_call);
		device.frames[1].qualification_hidden_reports.push_back(hidden_report);

		GDExtensionDeviceExit::QualificationTicket ticket;
		ticket.report.revision = 1;
		ticket.frame_refs = 1;
		GDExtensionDeviceExit::NativeSourceMember ticket_member;
		ticket_member.source.serial = ticket_member.source.completion_serial = 702;
		ticket_member.source.queue_index = 1;
		ticket_member.source.issue = RenderingDeviceDriver::IssueFact::KnownAccepted;
		ticket_member.source.completion = RenderingDeviceDriver::CompletionCapability::Fence;
		ticket_member.fact = 0;
		ticket.natives.push_back(ticket_member);
		ticket.facts.push_back({});
		device.frames[1].qualification_tickets.push_back(&ticket);

		// Part (a.1): Non-blocking poll must STILL return ERR_BUSY without calling native_call_wait().
		CHECK(device._qualification_poll_tickets(1, true) == ERR_BUSY);
		CHECK(driver.wait_calls == 0);
		CHECK_FALSE(driver.hidden_completed);
		CHECK_FALSE(driver.ticket_completed);

		// Part (a.2): Blocking _begin_frame(true) must wait on hidden reports (701) AND
		// ticket native members (702) + fence_wait, succeeding without spurious ERR_BUSY!
		device.qualification_frame_advance_pending = true;
		CapturedErrors errors;
		ERR_PRINT_OFF;
		CHECK(device._begin_frame(true) == OK);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK_FALSE(device.qualification_frame_advance_pending);
		CHECK(driver.hidden_completed);
		CHECK(driver.ticket_completed);
		CHECK(driver.hidden_waits >= 1);
		CHECK(driver.ticket_waits == 1);
		CHECK(driver.hidden_releases == 1);
		CHECK(driver.fence_waits == 1);
		CHECK(ticket.facts[0].completion == 2); // Complete
		CHECK(device.frames[1].qualification_hidden_reports.is_empty());
		CHECK(device.frames[1].qualification_tickets.is_empty());

		// Part (c.1): Resource creation (vertex, index, storage, uniform buffers) cleanly
		// resumes a pending ordinary frame advance via _ensure_recording_ready().
		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		const RID vb = device.vertex_buffer_create(16);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(vb.is_valid());
		CHECK_FALSE(device.qualification_frame_advance_pending);

		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		const RID ib = device.index_buffer_create(4, RenderingDevice::INDEX_BUFFER_FORMAT_UINT32);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(ib.is_valid());
		CHECK_FALSE(device.qualification_frame_advance_pending);

		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		const RID sb = device.storage_buffer_create(16);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(sb.is_valid());
		CHECK_FALSE(device.qualification_frame_advance_pending);

		device.qualification_frame_advance_pending = true;
		errors.reset();
		ERR_PRINT_OFF;
		const RID ub = device.uniform_buffer_create(16);
		ERR_PRINT_ON;
		CHECK(errors.count == 0);
		CHECK(ub.is_valid());
		CHECK_FALSE(device.qualification_frame_advance_pending);

		// Part (c.2): Fail-closed invariants preserved on genuine fence error,
		// readback callback draining, and production-owned disposal continuation!
		const uint32_t resets_before_fail_closed = driver.resets;
		device.frame_wait_error = ERR_TIMEOUT;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK_FALSE(device.vertex_buffer_create(16).is_valid());
		ERR_PRINT_ON;
		CHECK(driver.resets == resets_before_fail_closed);
		CHECK(errors.count == 1);
		CHECK(errors.has_substring("Resource recording is suspended during frame fence recovery or readback callbacks."));
		device.frame_wait_error = OK;

		device.frame_wait_draining = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK_FALSE(device.storage_buffer_create(16).is_valid());
		ERR_PRINT_ON;
		CHECK(driver.resets == resets_before_fail_closed);
		CHECK(errors.count == 1);
		CHECK(errors.has_substring("Resource recording is suspended during frame fence recovery or readback callbacks."));
		device.frame_wait_draining = false;

		device.native_disposal_continuation = {};
		device.native_disposal_continuation.production_owner = reinterpret_cast<const GDExtensionDeviceExit::ProductionRequest *>(uintptr_t(0x1));
		device.native_disposal_active = true;
		errors.reset();
		ERR_PRINT_OFF;
		CHECK_FALSE(device.uniform_buffer_create(16).is_valid());
		ERR_PRINT_ON;
		CHECK(device.native_disposal_active);
		CHECK(driver.resets == resets_before_fail_closed);
		CHECK(errors.count == 1);
		CHECK(errors.has_substring("Resource recording is suspended during frame fence recovery or readback callbacks."));
		device.native_disposal_continuation = {};
		device.native_disposal_active = false;

		// Teardown
		device.vertex_buffer_owner.free(vb);
		device.index_buffer_owner.free(ib);
		device.storage_buffer_owner.free(sb);
		device.uniform_buffer_owner.free(ub);
		device.frames.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
	static void bug118_transfer_worker_hidden_report_retains_observer() {
		struct Bug118Driver : TransferTestDriverBase {
			uint32_t observers_801 = 0;
			bool retired_801 = false;
			bool alive_801 = true;
			bool fail_retain_802 = false;
			bool retain_saw_blocking = false;
			bool release_saw_blocking = false;
			bool wait_saw_blocking = false;
			uint32_t fence_waits = 0;

			bool native_call_observation_supported() const override { return true; }
			Error native_call_retain(uint64_t serial) override {
				if (serial == 801) {
					if (!alive_801) {
						return ERR_DOES_NOT_EXIST;
					}
					retain_saw_blocking = retain_saw_blocking || native_call_blocking_allowed();
					++observers_801;
					return OK;
				}
				if (serial == 802 && fail_retain_802) {
					return ERR_BUSY;
				}
				return OK;
			}
			Error native_call_release(uint64_t serial) override {
				if (serial == 801) {
					if (!alive_801 || observers_801 == 0) {
						return ERR_DOES_NOT_EXIST;
					}
					release_saw_blocking = release_saw_blocking || native_call_blocking_allowed();
					--observers_801;
					if (observers_801 == 0 && retired_801) {
						alive_801 = false;
					}
					return OK;
				}
				return OK;
			}
			FencePollResult native_call_poll(uint64_t serial) override {
				FencePollResult out;
				if (serial == 801 && alive_801) {
					out.completed = true;
					out.completed_serial = 801;
					out.resolved_issue = IssueFact::KnownAccepted;
				}
				return out;
			}
			FencePollResult native_call_wait(uint64_t serial) override {
				wait_saw_blocking = wait_saw_blocking || native_call_blocking_allowed();
				return native_call_poll(serial);
			}
			Error native_call_recycle_wait(uint64_t) override { return OK; }
			Error fence_recycle(FenceID, uint64_t) override {
				// Mirrors Metal's retire_completion_records(): erases record immediately if observers == 0!
				retired_801 = true;
				if (observers_801 == 0) {
					alive_801 = false;
				}
				return OK;
			}
			Error fence_wait(FenceID) override {
				++fence_waits;
				return OK;
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.frames.resize(1);
		device.frames[0].command_buffer = RenderingDeviceDriver::CommandBufferID(31);
		device.frames[0].fence = RenderingDeviceDriver::FenceID(41);
		device.frames[0].fence_signaled = true;
		device.frames[0].qualification_epoch = 1;
		device.frames[0].transfer_worker_semaphores.push_back(RenderingDeviceDriver::SemaphoreID(51));

		RenderingDevice::TransferWorker worker;
		worker.index = 0;
		worker.submitted = true;
		worker.recording = false;
		worker.submission_pending = false;
		worker.operations_processed = 0;
		worker.operations_submitted = 1;
		worker.operations_counter = 1;
		worker.command_fence = RenderingDeviceDriver::FenceID(901);

		RenderingDeviceDriver::NativeCallFact call_801;
		call_801.serial = call_801.completion_serial = 801;
		call_801.queue_index = 3;
		call_801.issue = RenderingDeviceDriver::IssueFact::KnownAccepted;
		call_801.completion = RenderingDeviceDriver::CompletionCapability::Fence;
		call_801.frame_observer_owned = false;

		RenderingDeviceDriver::NativeCallFact call_802 = call_801;
		call_802.serial = call_802.completion_serial = 802;

		worker.last_submission.submission_serial = 55;
		worker.last_submission.issued = true;
		worker.last_submission.calls.push_back(call_801);
		worker.last_submission.calls.push_back(call_802);

		device.transfer_worker_pool.push_back(&worker);
		device.transfer_worker_pool_size = 1;
		device.transfer_worker_operation_used_by_draw.push_back(1);

		GDExtensionDeviceExit::QualificationTicket ticket;
		REQUIRE(ticket.credits.initialize(8, 1, 1, 1, 2) == OK);
		ticket.report.revision = 1;
		ticket.frame_refs = 1;
		device.frames[0].qualification_tickets.push_back(&ticket);

		// 1. Rollback safety: if retaining the second call fails with ERR_BUSY,
		//    the first call's frame observer is cleanly released and qualification_hidden_reports stays empty.
		driver.fail_retain_802 = true;
		CHECK(device._submit_transfer_workers(device.frames[0].command_buffer, true) == ERR_BUSY);
		CHECK(driver.observers_801 == 0);
		CHECK(device.frames[0].qualification_hidden_reports.is_empty());

		// 2. Primary BUG-118 fix: retaining worker->last_submission sets frame_observer_owned = true
		//    and keeps CompletionRecord alive across worker fence_recycle() until Frame 0 retires!
		driver.fail_retain_802 = false;
		worker.last_submission.calls.resize(1); // Keep only call_801
		REQUIRE(device._submit_transfer_workers(device.frames[0].command_buffer, true) == OK);
		CHECK(driver.retain_saw_blocking);
		REQUIRE(device.frames[0].qualification_hidden_reports.size() == 1);
		CHECK(device.frames[0].qualification_hidden_reports[0].calls[0].frame_observer_owned);
		CHECK_FALSE(worker.last_submission.calls[0].frame_observer_owned); // Original worker report not mutated.
		// Frame observer + ticket observer both retained 801.
		CHECK(driver.observers_801 >= 1);

		// Simulate ticket finishing its own release while Frame 0 still owns its hidden report observer.
		for (auto &member : ticket.natives) {
			if (member.retained && !member.owner_released) {
				REQUIRE(driver.native_call_release(member.source.serial) == OK);
				member.owner_released = true;
			}
		}
		CHECK(driver.observers_801 == 1); // Frame 0's frame_observer_owned still holds 801!

		// Next frame's _wait_for_transfer_worker recycles worker->fence (Metal retire_completion_records).
		// With BUG-118 fixed, observers_801 == 1 keeps alive_801 == true!
		REQUIRE(driver.fence_recycle(worker.command_fence, 55) == OK);
		CHECK(driver.retired_801);
		CHECK(driver.alive_801);

		// Frame 0 rotates back around and runs blocking _stall_for_frame(0, false):
		// Must complete with OK (not permanent ERR_BUSY!) and release 801 so CompletionRecord frees cleanly!
		driver.release_saw_blocking = false;
		driver.wait_saw_blocking = false;
		CHECK(device._stall_for_frame(0, false) == OK);
		CHECK(driver.wait_saw_blocking);
		CHECK(driver.release_saw_blocking);
		CHECK(device.frames[0].qualification_hidden_reports.is_empty());
		CHECK(driver.observers_801 == 0);
		CHECK_FALSE(driver.alive_801); // Cleanly deleted on frame observer release (zero leak!).
		CHECK(driver.fence_waits == 1);

		// Teardown
		device.frames[0].qualification_tickets.clear();
		device.transfer_worker_pool.clear();
		device.transfer_worker_pool_size = 0;
		device.transfer_worker_operation_used_by_draw.clear();
		device.frames.clear();
		device.driver = nullptr;
	}
	static void bug119a_draw_list_end_blocks_on_thread_safe() {
		TransferTestDriverBase driver;
		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 1, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		device.draw_graph.begin(true);
		device.draw_list.active = true;
		device.production_output_list_head_owner = reinterpret_cast<::RendererRD::ExternalOutputOwner *>(uintptr_t(0x1));
		device.production_output_list_head_read = UINT32_MAX;
		device.production_output_list_reads = 0;

		struct LockHolder {
			RenderingDevice *device = nullptr;
			std::atomic<bool> acquired{ false };
			std::atomic<bool> released{ false };
		} holder;
		holder.device = &device;

		Thread worker;
		worker.start(
				[](void *p_userdata) {
					auto *h = static_cast<LockHolder *>(p_userdata);
					h->device->_thread_safe_.lock();
					h->acquired.store(true, std::memory_order_release);
					OS::get_singleton()->delay_usec(8000);
					h->released.store(true, std::memory_order_release);
					h->device->_thread_safe_.unlock();
				},
				&holder);

		while (!holder.acquired.load(std::memory_order_acquire)) {
			OS::get_singleton()->delay_usec(50);
		}
		// Non-blocking path (used by particles_storage_external.cpp) still refuses cleanly when contended.
		CHECK(device._production_output_reads_close(false) == ERR_UNAVAILABLE);
		CHECK(device.draw_list.active);
		CHECK(device.production_output_list_head_owner != nullptr);

		// Blocking draw_list_end() must wait for _thread_safe_ and close the draw list cleanly.
		ERR_PRINT_OFF;
		device.draw_list_end();
		ERR_PRINT_ON;
		CHECK(holder.released.load(std::memory_order_acquire));
		CHECK_FALSE(device.draw_list.active);
		CHECK(device.production_output_list_head_owner == nullptr);

		worker.wait_to_finish();
		device.draw_graph.finalize();
		device.driver = nullptr;
	}
	static void bug119b_unknown_ticket_known_hidden_and_unsubmitted_worker() {
		struct Bug119BDriver final : TransferTestDriverBase {
			uint32_t observers_901 = 0;
			bool return_unknown_serial = true;
			bool native_call_observation_supported() const override { return true; }
			Error native_call_retain(uint64_t p_serial) override {
				if (p_serial == 901) {
					++observers_901;
					return OK;
				}
				return ERR_DOES_NOT_EXIST;
			}
			Error native_call_release(uint64_t p_serial) override {
				if (p_serial == 901 && observers_901 > 0) {
					--observers_901;
					return OK;
				}
				return ERR_DOES_NOT_EXIST;
			}
			FencePollResult native_call_poll(uint64_t p_serial) override {
				if (p_serial == 901) {
					FencePollResult out;
					out.completed = true;
					out.completed_serial = 901;
					out.resolved_issue = IssueFact::KnownAccepted;
					return out;
				}
				if (return_unknown_serial && p_serial == 999) {
					FencePollResult out;
					out.completed = true;
					out.completed_serial = 999;
					out.resolved_issue = IssueFact::IssuedUnknown; // Unrefined IssuedUnknown -> poll_native_source returns OK + State::Unknown!
					return out;
				}
				return {};
			}
			FencePollResult native_call_wait(uint64_t p_serial) override {
				return native_call_poll(p_serial);
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.frames.resize(1);
		device.frames[0].command_buffer = RenderingDeviceDriver::CommandBufferID(31);
		device.frames[0].fence = RenderingDeviceDriver::FenceID(41);
		device.frames[0].qualification_epoch = 1;
		device.frames[0].transfer_worker_semaphores.push_back(RenderingDeviceDriver::SemaphoreID(51));

		// 1. State::Unknown in blocking _qualification_poll_tickets must return FAILED (not infinite ERR_BUSY).
		GDExtensionDeviceExit::QualificationTicket unknown_ticket;
		REQUIRE(unknown_ticket.credits.initialize(8, 1, 1, 1, 2) == OK);
		unknown_ticket.report.revision = 1;
		unknown_ticket.frame_refs = 1;
		unknown_ticket.facts.push_back(GDExtensionQualificationFactV1{});
		GDExtensionDeviceExit::QualificationTicket::NativeMember mem;
		mem.source.serial = 999;
		mem.source.completion_serial = 999;
		mem.source.queue_index = 1;
		mem.source.issue = RenderingDeviceDriver::IssueFact::IssuedUnknown;
		mem.source.completion = RenderingDeviceDriver::CompletionCapability::CommandBuffer;
		mem.retained = true;
		mem.fact = 0;
		unknown_ticket.natives.push_back(mem);
		device.frames[0].qualification_tickets.push_back(&unknown_ticket);

		CHECK(device._qualification_poll_tickets(0, true) == ERR_BUSY);
		CHECK(device._qualification_poll_tickets(0, false) == FAILED);
		device.frames[0].qualification_tickets.clear();

		// 2. Unsubmitted worker with stale last_submission must be rejected with ERR_UNAVAILABLE
		//    in _qualification_admit_frame_ticket and _check_transfer_worker_operation.
		RenderingDevice::TransferWorker worker;
		worker.index = 0;
		worker.submitted = false;
		worker.recording = false;
		worker.submission_pending = false;
		worker.operations_processed = 0;
		worker.operations_submitted = 0;
		worker.operations_counter = 1;
		RenderingDeviceDriver::NativeCallFact call_901;
		call_901.serial = call_901.completion_serial = 901;
		call_901.queue_index = 3;
		call_901.issue = RenderingDeviceDriver::IssueFact::KnownAccepted;
		call_901.completion = RenderingDeviceDriver::CompletionCapability::Fence;
		call_901.frame_observer_owned = false;
		worker.last_submission.submission_serial = 66;
		worker.last_submission.issued = true;
		worker.last_submission.calls.push_back(call_901);

		device.transfer_worker_pool.push_back(&worker);
		device.transfer_worker_pool_size = 1;
		device.transfer_worker_operation_used_by_draw.push_back(1);

		GDExtensionDeviceExit::QualificationTicket admit_ticket;
		REQUIRE(admit_ticket.credits.initialize(8, 1, 1, 1, 2) == OK);
		CHECK(device._qualification_admit_frame_ticket(&admit_ticket) == ERR_UNAVAILABLE);

		// 3. Pre-existing known hidden report missing frame_observer_owned gets retained in _submit_transfer_workers.
		worker.submitted = true;
		worker.operations_submitted = 1;
		device.frames[0].qualification_hidden_reports.push_back(worker.last_submission);
		REQUIRE_FALSE(device.frames[0].qualification_hidden_reports[0].calls[0].frame_observer_owned);
		device.frames[0].qualification_tickets.push_back(&admit_ticket);
		admit_ticket.frame_refs = 1;
		REQUIRE(device._submit_transfer_workers(device.frames[0].command_buffer, true) == OK);
		REQUIRE(device.frames[0].qualification_hidden_reports.size() == 1);
		CHECK(device.frames[0].qualification_hidden_reports[0].calls[0].frame_observer_owned);
		CHECK(driver.observers_901 >= 1);

		// Clean release via _stall_for_frame
		for (auto &nm : admit_ticket.natives) {
			if (nm.retained && !nm.owner_released) {
				(void)driver.native_call_release(nm.source.serial);
				nm.owner_released = true;
			}
		}
		CHECK(device._stall_for_frame(0, false) == OK);
		CHECK(driver.observers_901 == 0);

		device.frames[0].qualification_tickets.clear();
		device.transfer_worker_pool.clear();
		device.transfer_worker_pool_size = 0;
		device.transfer_worker_operation_used_by_draw.clear();
		device.frames.clear();
		device.driver = nullptr;
	}
	static void bug125_fence_recycle_marks_chain_reports_returned_before_phase4_busy() {
		struct Bug125Driver final : TransferTestDriverBase {
			bool record_701_alive = true;
			uint32_t wait_calls_on_erased = 0;
			uint32_t poll_calls_on_erased = 0;
			uint8_t staging_bytes[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

			bool native_call_observation_supported() const override { return true; }
			FencePollResult native_call_poll(uint64_t p_serial) override {
				if (p_serial == 701) {
					if (!record_701_alive) {
						++poll_calls_on_erased;
						FencePollResult missing;
						missing.native_error = true;
						missing.native_code = ERR_DOES_NOT_EXIST;
						return missing;
					}
					FencePollResult ok;
					ok.completed = true;
					ok.completed_serial = 701;
					ok.resolved_issue = IssueFact::KnownAccepted;
					return ok;
				}
				return {};
			}
			FencePollResult native_call_wait(uint64_t p_serial) override {
				if (p_serial == 701 && !record_701_alive) {
					++wait_calls_on_erased;
					FencePollResult missing;
					missing.native_error = true;
					missing.native_code = ERR_DOES_NOT_EXIST;
					return missing;
				}
				return native_call_poll(p_serial);
			}
			FencePollResult fence_poll(FenceID, uint64_t p_serial) override {
				FencePollResult ok;
				ok.completed = true;
				ok.completed_serial = p_serial;
				ok.resolved_issue = IssueFact::KnownAccepted;
				return ok;
			}
			Error fence_recycle(FenceID, uint64_t) override {
				// Mirror Metal retire_completion_records(): 0-observer record is immediately erased!
				record_701_alive = false;
				return OK;
			}
			Error fence_wait(FenceID) override {
				record_701_alive = false;
				return OK;
			}
			uint8_t *buffer_map_observed(BufferID, int64_t &r_native_code) override {
				r_native_code = 0;
				return staging_bytes;
			}
			void buffer_unmap(BufferID) override {}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.frames.resize(1);
		device.frames[0].fence = RenderingDeviceDriver::FenceID(41);
		device.frames[0].fence_signaled = true;
		device.frames[0].primary_command_buffer_begun = true;
		device.frames[0].qualification_epoch = 1;

		RenderingDeviceDriver::QueueCallReport rep;
		rep.submission_serial = 701;
		rep.issued = true;
		RenderingDeviceDriver::NativeCallFact call_701;
		call_701.serial = call_701.completion_serial = 701;
		call_701.queue_index = 1;
		call_701.issue = RenderingDeviceDriver::IssueFact::KnownAccepted;
		call_701.completion = RenderingDeviceDriver::CompletionCapability::Fence;
		call_701.source_owner_returned = false;
		rep.calls.push_back(call_701);
		device.frames[0].chain_reports.push_back(rep);

		Ref<RenderingDevice::BufferGetDataResult> res;
		res.instantiate();
		res->qualification_owned = true;
		res->bytes.resize(8);
		res->issued_size = 8;
		RenderingDevice::BufferGetDataRequest req;
		req.result = res;
		req.result_offset = 0;
		req.size = 8;
		req.frame_local_index = 0;
		req.frame_local_count = 1;
		req.final_segment = true;
		device.frames[0].download_buffer_staging_buffers.push_back(RenderingDeviceDriver::BufferID(88));
		device.frames[0].download_buffer_copy_regions.push_back({ 0, 0, 8 });
		device.frames[0].download_buffer_get_data_requests.push_back(req);

		// Budget of 3 passes/receipts: Phase 0 poll(701) [1], Phase 3 fence_poll [2], Phase 3 fence_recycle [3] ->
		// erases record 701, then hits ERR_BUSY at Phase 4 readback WORK admission (pass 4)!
		RenderingDevice::NativeDisposalBudget b;
		b.receipts = 3;
		b.passes = 3;
		b.deadline_usec = OS::get_singleton()->get_ticks_usec() + 60000000ull;
		RenderingDevice::NativeDisposalUsage u;
		device.native_disposal_budget = &b;
		device.native_disposal_usage = &u;
		CHECK(device._native_disposal_stall_step(0) == ERR_BUSY);
		device.native_disposal_budget = nullptr;
		device.native_disposal_usage = nullptr;

		CHECK_FALSE(driver.record_701_alive);
		CHECK_FALSE(device.frames[0].fence_signaled);
		CHECK(device.frames[0].chain_reports[0].calls[0].source_owner_returned);
		CHECK(device.frames[0].download_buffer_get_data_requests.size() == 1);

		// Subsequent blocking _stall_for_frame(0, false) must NOT call native_call_wait(701)
		// on the erased completion record, and must deliver the pending readback cleanly with OK!
		CHECK(device._stall_for_frame(0, false) == OK);
		CHECK(driver.wait_calls_on_erased == 0);
		CHECK(driver.poll_calls_on_erased == 0);
		CHECK(res->delivered);
		CHECK(res->error == OK);
		CHECK(res->completed_size == 8);
		CHECK(device.frames[0].download_buffer_get_data_requests.is_empty());

		device.frames.clear();
		device.driver = nullptr;
	}
	static void bug128a_flush_command_queue_only_skips_qualification_pump() {
		RenderingServer *rs = RenderingServer::get_singleton();
		REQUIRE(rs != nullptr);
		CHECK(rs->has_method("flush_command_queue_only"));

		struct Bug128ADriver final : TransferTestDriverBase {
			uint32_t fence_polls = 0;
			uint32_t fence_waits = 0;
			uint32_t begin_segments = 0;
			FencePollResult fence_poll(FenceID, uint64_t p_serial) override {
				++fence_polls;
				FencePollResult ok;
				ok.completed = true;
				ok.completed_serial = p_serial;
				ok.resolved_issue = IssueFact::KnownAccepted;
				return ok;
			}
			Error fence_wait(FenceID) override {
				++fence_waits;
				return OK;
			}
			Error fence_recycle(FenceID, uint64_t) override { return OK; }
			bool command_pool_reset(CommandPoolID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begin_segments; }
			bool command_buffer_begin(CommandBufferID) override { return true; }
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.frames.resize(1);
		device.frames[0].fence = RenderingDeviceDriver::FenceID(41);
		device.frames[0].command_buffer = RenderingDeviceDriver::CommandBufferID(31);
		device.frames[0].command_pool = RenderingDeviceDriver::CommandPoolID(21);
		device.frames[0].qualification_epoch = 1;
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 1, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		device.qualification_frame_advance_pending = true;

		RenderingDevice *prev_rd = RenderingDevice::singleton;
		RenderingDevice::singleton = &device;

		// 1. Dynamic call("flush_command_queue_only") and direct flush_command_queue_only()
		//    must NOT invoke pump_qualification_frame_if_idle() / _native_disposal_maintenance().
		rs->call("flush_command_queue_only");
		rs->flush_command_queue_only();
		CHECK(device.qualification_frame_advance_pending.load());
		CHECK(driver.begin_segments == 0);
		CHECK(driver.fence_polls == 0);
		CHECK(driver.fence_waits == 0);

		// 2. By contrast, rs->sync() DOES invoke pump_qualification_frame_if_idle(), which
		//    advances the pending qualification frame.
		rs->sync();
		CHECK_FALSE(device.qualification_frame_advance_pending.load());
		CHECK(driver.begin_segments == 1);

		RenderingDevice::singleton = prev_rd;
		device.draw_graph.finalize();
		device.frames.clear();
		device.driver = nullptr;
	}
	static void bug175a_transient_busy_uniform_set_and_ensure_ready() {
		struct Bug175ADriver final : TransferTestDriverBase {
			uint32_t begin_segments = 0;
			uint32_t end_segments = 0;
			uint32_t executes = 0;
			FencePollResult fence_poll(FenceID, uint64_t p_serial) override {
				FencePollResult ok;
				ok.completed = true;
				ok.completed_serial = p_serial;
				ok.resolved_issue = IssueFact::KnownAccepted;
				return ok;
			}
			bool native_call_observation_supported() const override { return false; }
			bool native_issue_bound(NativeIssueKind, uint32_t, uint32_t &r_bound) const override {
				r_bound = 1;
				return true;
			}
			Error fence_wait(FenceID) override { return OK; }
			Error fence_recycle(FenceID, uint64_t) override { return OK; }
			bool command_pool_reset(CommandPoolID) override { return true; }
			void begin_segment(uint32_t, uint32_t) override { ++begin_segments; }
			void end_segment() override { ++end_segments; }
			Error end_segment_checked(bool) override {
				++end_segments;
				return OK;
			}
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void command_buffer_end(CommandBufferID) override {}
			Error command_queue_execute_and_present(CommandQueueID, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
				++executes;
				QueueCallReport report;
				report.issued = true;
				record_queue_call_report(report);
				return OK;
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.main_queue = RenderingDeviceDriver::CommandQueueID(11);
		device.present_queue = device.main_queue;
		device.frames.resize(2);
		for (uint32_t i = 0; i < 2; ++i) {
			device.frames[i].fence = RenderingDeviceDriver::FenceID(41 + i);
			device.frames[i].command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			device.frames[i].command_pool = RenderingDeviceDriver::CommandPoolID(21 + i);
			device.frames[i].fence_signaled = false;
			device.frames[i].primary_command_buffer_begun = false;
			device.frames[i].qualification_epoch = 1 + i;
		}
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);

		// 1. Transient qualification_graph_closed must NOT claim a fatal fence failure,
		//    and _uniform_set_create_qualification for a managed caller must propagate
		//    ERR_BUSY to last_uniform_set_create_error with ZERO errors logged.
		device.frames[0].qualification_graph_closed = true;
		device.frames[0].primary_command_buffer_begun = true;
		CHECK(device._recording_fatal_error() == OK);
		CHECK(device._recording_error() == ERR_BUSY);
		const String transient_msg = device._recording_suspended_message(ERR_BUSY);
		CHECK(transient_msg.contains("graph_closed=1"));
		CHECK_FALSE(transient_msg.contains("frame fence wait failure"));

		FrameErrors errors;
		GDExtensionDeviceExit::QualificationPhysicalReturn fake_cell;
		ERR_PRINT_OFF;
		const RID busy_set = device._uniform_set_create_qualification(VectorView<RenderingDevice::Uniform>(), RID(), 0, false, &fake_cell, nullptr);
		ERR_PRINT_ON;
		CHECK(busy_set.is_null());
		CHECK(device.last_uniform_set_create_error == ERR_BUSY);
		CHECK(errors.count == 0);

		// 2. Ordinary compute_list_begin() resumes qualification_graph_closed via
		//    _ensure_recording_ready() cleanly without logging any error.
		errors.count = 0;
		const RenderingDevice::ComputeListID cl = device.compute_list_begin();
		CHECK(cl != RenderingDevice::ComputeListID(RenderingDevice::INVALID_ID));
		CHECK(errors.count == 0);
		CHECK(device._recording_error() == OK);
		CHECK(driver.executes == 1);
		CHECK(driver.begin_segments == 1);
		device.compute_list_end();

		// 3. ensure_ordinary_draw_ready() pumps ordinary (non-production) native disposal
		//    and returns OK, while returning ERR_BUSY cleanly during frame_wait_draining.
		device.frames[device.frame].fence_signaled = false;
		device.qualification_frame_advance_pending = true;
		device.native_disposal_continuation = {};
		device.native_disposal_continuation.serial = 1;
		device.native_disposal_continuation.phase = 4;
		device.native_disposal_continuation.target = uint32_t(device.frame);
		device.native_disposal_active.store(true, std::memory_order_release);
		errors.count = 0;
		CHECK(device.ensure_ordinary_draw_ready() == OK);
		CHECK(errors.count == 0);
		CHECK_FALSE(device.native_disposal_active.load());
		CHECK_FALSE(device.qualification_frame_advance_pending.load());

		device.frame_wait_draining.store(true);
		CHECK(device.ensure_ordinary_draw_ready() == ERR_BUSY);
		device.frame_wait_draining.store(false);

		// 4. Actual fatal frame_wait_error reports the fatal fence-wait message.
		device.frame_wait_error.store(FAILED);
		CHECK(device._recording_fatal_error() == FAILED);
		CHECK(device._recording_suspended_message(FAILED).contains("frame fence wait failure"));
		CHECK(device.ensure_ordinary_draw_ready() == FAILED);
		device.frame_wait_error.store(OK);

		device.native_disposal_continuation = {};
		device.native_disposal_active.store(false, std::memory_order_release);
		device.frames.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
	static void bug174_thread_safe_pending_production_maintenance() {
		struct Bug174Driver final : TransferTestDriverBase {
			bool native_call_observation_supported() const override { return false; }
			bool native_issue_bound(NativeIssueKind, uint32_t, uint32_t &r_bound) const override {
				r_bound = 1;
				return true;
			}
			Error qualification_prepare_segment(QueueCallReport &r_report, bool) override {
				r_report = {};
				return OK;
			}
			FencePollResult fence_poll(FenceID, uint64_t p_serial) override {
				FencePollResult ok;
				ok.completed = true;
				ok.completed_serial = p_serial;
				ok.resolved_issue = IssueFact::KnownAccepted;
				return ok;
			}
			Error fence_wait(FenceID) override { return OK; }
			Error fence_recycle(FenceID, uint64_t) override { return OK; }
			bool command_pool_reset(CommandPoolID) override { return true; }
			bool command_buffer_begin(CommandBufferID) override { return true; }
			void command_buffer_end(CommandBufferID) override {}
			void begin_segment(uint32_t, uint32_t) override {}
			void end_segment() override {}
			Error end_segment_checked(bool) override { return OK; }
			Error command_queue_execute_and_present(CommandQueueID, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
				QueueCallReport report;
				report.issued = true;
				record_queue_call_report(report);
				return OK;
			}
		} driver;

		RenderingDevice device;
		device.driver = &driver;
		device.render_thread_id = Thread::get_caller_id();
		device.is_main_instance = true;
		device.main_queue = RenderingDeviceDriver::CommandQueueID(11);
		device.present_queue = device.main_queue;
		device.frames.resize(2);
		for (uint32_t i = 0; i < 2; ++i) {
			device.frames[i].fence = RenderingDeviceDriver::FenceID(41 + i);
			device.frames[i].command_buffer = RenderingDeviceDriver::CommandBufferID(31 + i);
			device.frames[i].command_pool = RenderingDeviceDriver::CommandPoolID(21 + i);
			device.frames[i].fence_signaled = false;
			device.frames[i].primary_command_buffer_begun = false;
		}
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 2, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);

		auto query_from_other_thread = [&device]() -> bool {
			struct Probe {
				const RenderingDevice *rd = nullptr;
				std::atomic<bool> observed{ false };
				std::atomic<bool> different_thread{ false };
			} probe{ &device };
			Thread worker;
			worker.start([](void *p_ud) {
				auto *p = static_cast<Probe *>(p_ud);
				p->different_thread.store(p->rd->render_thread_id != Thread::get_caller_id(), std::memory_order_release);
				p->observed.store(p->rd->has_pending_production_frame_maintenance(), std::memory_order_release);
			}, &probe);
			worker.wait_to_finish();
			REQUIRE(probe.different_thread.load(std::memory_order_acquire));
			return probe.observed.load(std::memory_order_acquire);
		};

		// 1. Idle -> false on both RT and non-RT threads.
		CHECK_FALSE(device.has_pending_production_frame_maintenance());
		CHECK_FALSE(query_from_other_thread());

		// 2. Ordinary (non-production) maintenance paused on tight budget -> false on both threads.
		RenderingDevice::NativeDisposalBudget tight_budget;
		tight_budget.passes = 1;
		tight_budget.receipts = 1;
		tight_budget.deadline_usec = OS::get_singleton()->get_ticks_usec() + 1000000;
		RenderingDevice::NativeDisposalBudget generous_budget;
		generous_budget.passes = 64;
		generous_budget.receipts = 128;
		generous_budget.deadline_usec = OS::get_singleton()->get_ticks_usec() + 5000000;
		device.frames[device.frame].primary_command_buffer_begun = true;
		RenderingDevice::NativeDisposalUsage usage;
		CHECK(device._native_disposal_maintenance_step(tight_budget, usage, nullptr, nullptr, Ref<NativeHeightRange>(), false) == ERR_BUSY);
		CHECK(device.native_disposal_active.load(std::memory_order_acquire));
		CHECK_FALSE(device.has_pending_production_frame_maintenance());
		CHECK_FALSE(query_from_other_thread());

		// Finish ordinary maintenance.
		usage = {};
		CHECK(device._native_disposal_maintenance_step(generous_budget, usage, nullptr, nullptr, Ref<NativeHeightRange>(), false) == OK);
		CHECK_FALSE(device.native_disposal_active.load(std::memory_order_acquire));

		// 3. Production-owned maintenance paused on tight budget -> true on BOTH RT and non-RT threads!
		const auto *fake_owner = reinterpret_cast<const GDExtensionDeviceExit::ProductionRequest *>(uintptr_t(0x1));
		device.frames[0].fence_signaled = false;
		device.frames[1].fence_signaled = false;
		device.frames[device.frame].primary_command_buffer_begun = true;
		usage = {};
		CHECK(device._native_disposal_maintenance_step(tight_budget, usage, fake_owner, nullptr, Ref<NativeHeightRange>(), false) == ERR_BUSY);
		CHECK(device.native_disposal_active.load(std::memory_order_acquire));
		CHECK(device.has_pending_production_frame_maintenance());
		CHECK(query_from_other_thread());

		// 4. Fatal frame error suppresses pending-maintenance deferral on both threads.
		device.frame_wait_error.store(FAILED, std::memory_order_release);
		CHECK_FALSE(device.has_pending_production_frame_maintenance());
		CHECK_FALSE(query_from_other_thread());
		device.frame_wait_error.store(OK, std::memory_order_release);
		CHECK(query_from_other_thread());

		// 5. Completing production-owned maintenance clears both threads back to false.
		usage = {};
		CHECK(device._native_disposal_maintenance_step(generous_budget, usage, fake_owner, nullptr, Ref<NativeHeightRange>(), false) == OK);
		CHECK_FALSE(device.native_disposal_active.load(std::memory_order_acquire));
		CHECK_FALSE(device.has_pending_production_frame_maintenance());
		CHECK_FALSE(query_from_other_thread());

		device.frames.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
	static void attach_native_source(RenderingDevice &device, RenderingDeviceDriver &driver) {
		device.driver = &driver;
		device.frames.resize(1);
		RenderingDeviceDriver::QueueCallReport report;
		RenderingDeviceDriver::NativeCallFact fact;
		fact.serial = fact.completion_serial = 17;
		report.calls.push_back(fact);
		device.frames[0].chain_reports.push_back(report);
	}
	static bool native_source_returned(RenderingDevice &device) { return device.frames[0].chain_reports[0].calls[0].source_owner_returned; }

	static void attach(RenderingDevice &device, RenderingDeviceDriver &driver, const Callable &callback) {
		device.driver = &driver;
		device.frames.resize(1);
		auto &frame = device.frames[0];
		frame.fence = RenderingDeviceDriver::FenceID(41);
		frame.fence_signaled = true;
		frame.primary_command_buffer_begun = true;
		RenderingDevice::BufferGetDataRequest request;
		request.size = 4;
		request.frame_local_count = 1;
		request.callback = callback;
		request.result.instantiate();
		request.result->bytes.resize(4);
		frame.download_buffer_get_data_requests.push_back(request);
		frame.download_buffer_staging_buffers.push_back(RenderingDeviceDriver::BufferID(51));
		RenderingDeviceDriver::BufferCopyRegion region;
		region.size = 4;
		frame.download_buffer_copy_regions.push_back(region);
		RenderingDevice::Buffer retained;
		retained.driver_id = RenderingDeviceDriver::BufferID(61);
		frame.buffers_to_dispose_of.push_back(retained);
		device.upload_staging_buffers.blocks.resize(1);
		device.upload_staging_buffers.blocks.write[0].frame_used = 9;
		device.upload_staging_buffers.blocks.write[0].fill_amount = 16;
	}
	static bool signaled(const RenderingDevice &device) { return device.frames[0].fence_signaled; }
	static uint32_t pending(const RenderingDevice &device) { return device.frames[0].download_buffer_get_data_requests.size(); }
	static bool disposal_pending(const RenderingDevice &device) { return device.frames[0].buffers_to_dispose_of.front() != nullptr; }
	static Error stage(RenderingDevice &device, bool flush) {
		return device._staging_buffer_execute_required_action(device.upload_staging_buffers,
				flush ? RenderingDevice::STAGING_REQUIRED_ACTION_FLUSH_AND_STALL_ALL : RenderingDevice::STAGING_REQUIRED_ACTION_STALL_PREVIOUS);
	}
	static bool staging_retained(const RenderingDevice &device) {
		return device.upload_staging_buffers.blocks[0].frame_used == 9 && device.upload_staging_buffers.blocks[0].fill_amount == 16;
	}
	static void age_staging(RenderingDevice &device) {
		device.frames_drawn = 20;
		device.upload_staging_buffers.block_size = 64;
		device.upload_staging_buffers.max_size = 64;
	}
	static Error allocate_staging(RenderingDevice &device) {
		uint32_t offset = 0;
		uint32_t size = 0;
		RenderingDevice::StagingRequiredAction action;
		return device._staging_buffer_allocate(device.upload_staging_buffers, 8, 4, offset, size, action);
	}
	static int frame_index(const RenderingDevice &device) { return device.frame; }
	static void previous_slot_fixture(RenderingDevice &device) {
		device.frames.resize(2);
		device.frame = 1;
		device.frames[1].primary_command_buffer_begun = true;
	}
	static Error retry_previous(RenderingDevice &device) { return device._stall_for_previous_frames(); }
	static void use_texture_request(RenderingDevice &device, const Callable &callback) {
		auto &frame = device.frames[0];
		frame.download_buffer_get_data_requests.clear();
		frame.download_buffer_staging_buffers.clear();
		frame.download_buffer_copy_regions.clear();
		RenderingDevice::TextureGetDataRequest request;
		request.format = RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM;
		request.width = request.height = request.depth = request.mipmaps = 1;
		request.frame_local_count = 1;
		request.callback = callback;
		request.result.instantiate();
		request.result->bytes.resize(4);
		request.result->issued_regions = 1;
		frame.download_texture_get_data_requests.push_back(request);
		frame.download_texture_staging_buffers.push_back(RenderingDeviceDriver::BufferID(51));
		RenderingDeviceDriver::BufferTextureCopyRegion region;
		region.row_pitch = 4;
		frame.download_buffer_texture_copy_regions.push_back(region);
		frame.download_texture_mipmap_offsets.push_back(0);
		device.texture_download_region_size_px = 1;
	}
	static uint32_t pending_texture(const RenderingDevice &device) { return device.frames[0].download_texture_get_data_requests.size(); }
	static auto prepare_issue(RenderingDevice &device, bool primary_began = true, uint32_t size = 4) {
		auto &frame = device.frames[0];
		frame.fence_signaled = false;
		frame.command_buffer = RenderingDeviceDriver::CommandBufferID(11);
		device.draw_graph.initialize(device.driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 1, RenderingDeviceDriver::CommandQueueFamilyID(1), 0);
		device.draw_graph.begin(primary_began);
		auto result = frame.download_buffer_get_data_requests[0].result;
		frame.download_buffer_get_data_requests[0].size = size;
		frame.download_buffer_copy_regions[0].size = size;
		const auto handle = device.draw_graph.add_buffer_get_data(RenderingDeviceDriver::BufferID(71), nullptr, RenderingDeviceDriver::BufferID(51), { 0, 0, size });
		result->copies.push_back({ handle, RenderingDeviceDriver::BufferID(71), RenderingDeviceDriver::BufferID(51), { 0, 0, size }, false, RenderingDeviceGraph::RecordMappingState::Pending, UINT32_MAX, RenderingDeviceDriver::CommandBufferID(), false, OK, {} });
		return result;
	}
	static void add_idle_slot(RenderingDevice &device) { device.frames.resize(2); }
	static void invalidate_graph(RenderingDevice &device) { device.draw_graph.begin(); }
	static void record_next_graph(RenderingDevice &device) {
		auto &frame = device.frames[0];
		frame.fence_signaled = false;
		// The RD recording epoch was opened by _begin_frame(), not just graph.begin().
		auto &request = frame.download_buffer_get_data_requests[0];
		const auto region = frame.download_buffer_copy_regions[0];
		const auto handle = device.draw_graph.add_buffer_get_data(RenderingDeviceDriver::BufferID(71), nullptr, RenderingDeviceDriver::BufferID(51), region);
		request.result->copies.push_back({ handle, RenderingDeviceDriver::BufferID(71), RenderingDeviceDriver::BufferID(51), region, false, RenderingDeviceGraph::RecordMappingState::Pending, UINT32_MAX, RenderingDeviceDriver::CommandBufferID(), false, OK, {} });
	}
	static void separate_present(RenderingDevice &device) {
		device.main_queue = RenderingDeviceDriver::CommandQueueID(1);
		device.present_queue = RenderingDeviceDriver::CommandQueueID(2);
		device.frames[0].semaphore = RenderingDeviceDriver::SemaphoreID(42);
		device.frames[0].swap_chains_to_present.push_back(RenderingDeviceDriver::SwapChainID(3));
	}
	static const auto &present_report(const RenderingDevice &device) { return device.frames[0].present_report; }
	static void seal_split_readbacks(RenderingDevice &device) {
		auto &frame = device.frames[0];
		auto &request = frame.download_buffer_get_data_requests[0];
		request.size = 12;
		request.frame_local_count = 3;
		request.result->bytes.resize(12);
		for (uint32_t i = 1; i < 3; i++) {
			device.draw_graph.add_draw_list_begin(RenderingDeviceDriver::RenderPassID(), RenderingDeviceDriver::FramebufferID(), Rect2i(), {}, {}, {}, 0, true);
			device.draw_graph.add_draw_list_end();
			const RenderingDeviceDriver::BufferID destination(51 + i);
			const RenderingDeviceDriver::BufferCopyRegion region{ i * 4, 0, 4 };
			const auto handle = device.draw_graph.add_buffer_get_data(RenderingDeviceDriver::BufferID(71), nullptr, destination, region);
			request.result->copies.push_back({ handle, RenderingDeviceDriver::BufferID(71), destination, region, false, RenderingDeviceGraph::RecordMappingState::Pending, UINT32_MAX, RenderingDeviceDriver::CommandBufferID(), false, OK, {} });
			frame.download_buffer_staging_buffers.push_back(destination);
			frame.download_buffer_copy_regions.push_back(region);
		}
		auto command = frame.command_buffer;
		device.draw_graph.end(false, false, command, frame.command_buffer_pool);
		device._seal_buffer_readback_records();
	}
	static auto split_first_segment(RenderingDevice &device) {
		auto &request = device.frames[0].download_buffer_get_data_requests[0];
		request.size = 2;
		request.final_segment = false;
		device.frames[0].download_buffer_copy_regions[0].size = 2;
		return request.result;
	}
	static void next_segment(RenderingDevice &device, const Ref<RenderingDevice::BufferGetDataResult> &result, const Callable &callback, uint32_t offset = 2, uint32_t size = 2) {
		auto &frame = device.frames[0];
		frame.fence_signaled = true;
		RenderingDevice::BufferGetDataRequest request;
		request.size = size;
		request.result_offset = offset;
		request.frame_local_count = 1;
		request.callback = callback;
		request.result = result;
		frame.download_buffer_get_data_requests.push_back(request);
		frame.download_buffer_staging_buffers.push_back(RenderingDeviceDriver::BufferID(51));
		RenderingDeviceDriver::BufferCopyRegion region;
		region.src_offset = offset;
		region.dst_offset = 2;
		region.size = size;
		frame.download_buffer_copy_regions.push_back(region);
	}
	// Only native objects and allocator capacity are supplied by this fixture.
	// The original _begin_frame opens recording; the public API creates every request.
	static Error prepare_texture_api(RenderingDevice &device, RenderingDeviceDriver &driver) {
		device.driver = &driver;
		device.main_queue_family = driver.command_queue_family_get(RenderingDeviceDriver::COMMAND_QUEUE_FAMILY_GRAPHICS_BIT);
		device.main_queue = driver.command_queue_create(device.main_queue_family, true);
		device.present_queue = device.main_queue;
		device.frames.resize(1);
		auto &frame = device.frames[0];
		frame.command_pool = driver.command_pool_create(device.main_queue_family, RenderingDeviceDriver::COMMAND_BUFFER_TYPE_PRIMARY);
		frame.command_buffer = driver.command_buffer_create(frame.command_pool);
		frame.command_buffer_pool.pool = frame.command_pool;
		frame.semaphore = driver.semaphore_create();
		frame.fence = driver.fence_create();
		device.draw_graph.initialize(&driver, [](RenderingDeviceDriver *, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, VectorView<RenderingDeviceDriver::AttachmentLoadOp>, VectorView<RenderingDeviceDriver::AttachmentStoreOp>, void *) { return RenderingDeviceDriver::RenderPassID(); }, 1, device.main_queue_family, 0);
		device.texture_download_region_size_px = 4;
		device.download_staging_buffers.block_size = 32;
		device.download_staging_buffers.max_size = 32;
		device.download_staging_buffers.usage_bits = RenderingDeviceDriver::BUFFER_USAGE_TRANSFER_TO_BIT;
		const Error allocated = device._insert_staging_block(device.download_staging_buffers);
		return allocated == OK ? device._begin_frame() : allocated;
	}
	static void texture_api_max_staging(RenderingDevice &device, uint64_t bytes) { device.download_staging_buffers.max_size = bytes; }
	static Vector3i texture_api_staged_rows(const RenderingDevice &device) {
		const auto &frame = device.frames[device.frame];
		return Vector3i(frame.download_texture_staging_buffers.size(), frame.download_buffer_texture_copy_regions.size(), frame.download_texture_mipmap_offsets.size());
	}
	static uint32_t texture_api_pending(const RenderingDevice &device) { return device.frames[device.frame].download_texture_get_data_requests.size(); }
	static Error finish_texture_api(RenderingDevice &device) { return device._flush_and_stall_for_all_frames(); }
	static Error repeat_texture_drain(RenderingDevice &device) { return device._stall_for_frame(device.frame); }
	static void detach_texture_api(RenderingDevice &device) {
		// Test teardown only: no native work exists behind this CPU boundary.
		device._free_pending_resources(device.frame);
		device.download_staging_buffers.blocks.clear();
		detach(device);
	}
	static void detach(RenderingDevice &device) {
		// These handles belong to the fake fixture, not a native driver.
		device.frames.clear();
		device.upload_staging_buffers.blocks.clear();
		device.main_queue = RenderingDeviceDriver::CommandQueueID();
		device.present_queue = RenderingDeviceDriver::CommandQueueID();
		device.driver = nullptr;
	}
};

TEST_CASE("[K03][FrameWait] ordinary native source retirement waits while typed Busy retains source") {
	class NativeDriver : public TransferTestDriverBase {
	public:
		int bounded = 0, blocking = 0;
		bool native_call_observation_supported() const override { return true; }
		FencePollResult native_call_poll(uint64_t serial) override {
			FencePollResult r;
			r.completed = true;
			r.completed_serial = serial;
			return r;
		}
		FencePollResult native_call_wait(uint64_t serial) override { return native_call_poll(serial); }
		Error native_call_recycle(uint64_t serial) override {
			CHECK(serial == 17);
			++bounded;
			return ERR_BUSY;
		}
		// Ordinary retirement uses the blocking backend route.
		Error native_call_recycle_wait(uint64_t serial) override {
			CHECK(serial == 17);
			++blocking;
			return OK;
		}
	} driver;
	RenderingDevice device;
	TestFrameWaitAccess::attach_native_source(device, driver);
	CHECK(device._stall_for_frame(0, true) == ERR_BUSY);
	CHECK_FALSE(TestFrameWaitAccess::native_source_returned(device));
	CHECK(device._stall_for_frame(0, false) == OK);
	CHECK(TestFrameWaitAccess::native_source_returned(device));
	CHECK(driver.bounded == 1);
	CHECK(driver.blocking == 1);
	TestFrameWaitAccess::detach(device);
}

namespace TestRenderingDeviceFrameWait {

class Driver : public TransferTestDriverBase {
public:
	Error result = ERR_TIMEOUT;
	int waits = 0;
	int maps = 0;
	int unmaps = 0;
	int resets = 0;
	bool map_failure = false;
	bool reset_result = true;
	bool begin_result = true;
	int begins = 0;
	Error queue_result = ERR_OUT_OF_MEMORY;
	bool native_issued = false;
	int queue_calls = 0;
	bool fail_present = false;
	int fail_call = 0;
	uint64_t next_command = 12;
	uint8_t bytes[4] = { 1, 2, 3, 4 };
	Error fence_wait(FenceID) override {
		waits++;
		return result;
	}
	uint8_t *buffer_map(BufferID) override {
		maps++;
		return map_failure ? nullptr : bytes;
	}
	void buffer_unmap(BufferID) override { unmaps++; }
	bool command_pool_reset(CommandPoolID) override {
		resets++;
		return reset_result;
	}
	void command_copy_buffer(CommandBufferID, BufferID, BufferID, VectorView<BufferCopyRegion>) override {}
	void command_pipeline_barrier(CommandBufferID, BitField<PipelineStageBits>, BitField<PipelineStageBits>, VectorView<MemoryAccessBarrier>, VectorView<BufferBarrier>, VectorView<TextureBarrier>, VectorView<AccelerationStructureBarrier>) override {}
	void command_buffer_end(CommandBufferID) override {}
	CommandBufferID command_buffer_create(CommandPoolID) override { return CommandBufferID(next_command++); }
	bool command_buffer_begin(CommandBufferID) override { return begin_result; }
	void begin_segment(uint32_t, uint32_t) override { begins++; }
	SemaphoreID semaphore_create() override { return SemaphoreID(13); }
	void command_insert_breadcrumb(CommandBufferID, uint32_t) override {}
	void end_segment() override {}
	Error command_queue_execute_and_present(CommandQueueID queue, VectorView<SemaphoreID>, VectorView<CommandBufferID>, VectorView<SemaphoreID>, FenceID, VectorView<SwapChainID>) override {
		queue_calls++;
		const Error error = fail_present && queue == CommandQueueID(2) ? ERR_UNAVAILABLE : (fail_call == queue_calls ? ERR_OUT_OF_MEMORY : queue_result);
		QueueCallReport report;
		report.issued = native_issued;
		report.error = error;
		report.native_code = error != OK ? -731 : 0;
		report.submission_serial = native_issued ? 22 + queue_calls : 0;
		NativeCallFact call;
		call.serial = queue_calls;
		call.issue = native_issued ? IssueFact::IssuedUnknown : IssueFact::NotIssued;
		call.error = error;
		call.native_code = report.native_code;
		report.calls.push_back(call);
		record_queue_call_report(report);
		return error;
	}
};

static int callbacks = 0;
static PackedByteArray received;
static RenderingDevice *reentrant_device = nullptr;
static Error reentrant_result = OK;
static Error reentrant_begin_result = OK;
static void receive(PackedByteArray data) {
	callbacks++;
	received = data;
	if (reentrant_device) {
		ERR_PRINT_OFF;
		reentrant_device->swap_buffers(false);
		reentrant_device->sync();
		reentrant_device->draw_command_begin_label(Span<char>(), Color());
		reentrant_device->draw_command_end_label();
		CHECK_FALSE(reentrant_device->storage_buffer_create(4).is_valid());
		ERR_PRINT_ON;
		reentrant_begin_result = reentrant_device->_begin_frame();
		reentrant_result = reentrant_device->buffer_get_data_async(RID(), callable_mp_static(receive));
	}
}

// This mock implements only the native boundary. Requests, tile layout, staging
// reuse, graph issue, and callback draining all run through the original RD API.
class TextureAPIDriver : public Driver {
public:
	HashMap<uint64_t, Vector<uint8_t>> buffers;
	HashMap<uint64_t, uint32_t> texture_widths;
	uint64_t next_buffer = 100;
	uint64_t next_texture = 200;
	int copies = 0;
	int fail_map_at = 0;
	int invalid_texture_copies = 0;
	bool fail_next_buffer_create = false;
	int failed_buffer_creates = 0;
	RenderingDevice *allocation_observer = nullptr;
	Vector3i rows_at_failed_create;

	TextureAPIDriver() { result = OK; queue_result = OK; native_issued = true; }
	CommandQueueFamilyID command_queue_family_get(BitField<CommandQueueFamilyBits>, RenderingContextDriver::SurfaceID = 0) override { return CommandQueueFamilyID(1); }
	CommandQueueID command_queue_create(CommandQueueFamilyID family, bool) override {
		CHECK(family == CommandQueueFamilyID(1));
		return CommandQueueID(2);
	}
	CommandPoolID command_pool_create(CommandQueueFamilyID family, CommandBufferType type) override {
		CHECK(family == CommandQueueFamilyID(1));
		CHECK(type == COMMAND_BUFFER_TYPE_PRIMARY);
		return CommandPoolID(3);
	}
	FenceID fence_create() override { return FenceID(41); }
	uint64_t api_trait_get(ApiTrait trait) override {
		if (trait == API_TRAIT_TEXTURE_TRANSFER_ALIGNMENT) {
			return 32;
		}
		return RenderingDeviceDriver::api_trait_get(trait);
	}
	uint64_t limit_get(Limit) override { return 1024; }
	void set_object_name(ObjectType, ID, const String &) override {}
	TextureID texture_create(const TextureFormat &format, const TextureView &) override {
		const TextureID id(next_texture++);
		texture_widths[id.id] = format.width;
		return id;
	}
	uint64_t texture_get_allocation_size(TextureID id) override { return texture_widths[id.id] * texture_widths[id.id]; }
	BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat, bool) override { return TEXTURE_USAGE_CAN_COPY_FROM_BIT; }
	void texture_free(TextureID id) override { texture_widths.erase(id.id); }
	BufferID buffer_create(uint64_t size, BitField<BufferUsageBits>, MemoryAllocationType, uint64_t) override {
		if (fail_next_buffer_create) {
			fail_next_buffer_create = false;
			++failed_buffer_creates;
			if (allocation_observer) {
				rows_at_failed_create = TestFrameWaitAccess::texture_api_staged_rows(*allocation_observer);
			}
			return {};
		}
		const BufferID id(next_buffer++);
		buffers[id.id].resize(size);
		buffers[id.id].fill(0xee);
		return id;
	}
	void buffer_free(BufferID id) override { buffers.erase(id.id); }
	uint8_t *buffer_map(BufferID id) override {
		++maps;
		return fail_map_at == maps ? nullptr : buffers[id.id].ptrw();
	}
	void command_copy_texture_to_buffer(CommandBufferID, TextureID source, TextureLayout, BufferID destination, VectorView<BufferTextureCopyRegion> regions) override {
		for (uint32_t region_index = 0; region_index < regions.size(); ++region_index) {
			const auto &region = regions[region_index];
			++copies;
			REQUIRE(region.texture_subresource.mipmap == 0);
			REQUIRE(region.texture_subresource.layer == 0);
			const uint32_t *source_width = texture_widths.getptr(source.id);
			if (!source_width) {
				++invalid_texture_copies;
				continue;
			}
			const uint32_t width = *source_width;
			for (int y = 0; y < region.texture_region_size.y; ++y) {
				for (int x = 0; x < region.texture_region_size.x; ++x) {
					const uint32_t offset = region.buffer_offset + y * region.row_pitch + x;
					REQUIRE(offset < uint32_t(buffers[destination.id].size()));
					buffers[destination.id].ptrw()[offset] = 1 + region.texture_offset.x + x + (region.texture_offset.y + y) * width;
				}
			}
		}
	}
};

// Always detach the fake native boundary, including when a regression assertion
// aborts the test body. Cleanup does not submit or manufacture readback requests.
struct TextureAPIScope {
	RenderingDevice &device;
	Vector<RID> textures;
	explicit TextureAPIScope(RenderingDevice &p_device) : device(p_device) {}
	RID keep(RID texture) {
		textures.push_back(texture);
		return texture;
	}
	~TextureAPIScope() {
		for (RID texture : textures) {
			if (device.texture_is_valid(texture)) {
				device.free_rid(texture);
			}
		}
		TestFrameWaitAccess::detach_texture_api(device);
	}
};

static RID create_api_texture(RenderingDevice &device, uint32_t size = 8) {
	RenderingDevice::TextureFormat format;
	format.format = RenderingDevice::DATA_FORMAT_R8_UNORM;
	format.texture_type = RenderingDevice::TEXTURE_TYPE_2D;
	format.width = format.height = size;
	format.depth = format.array_layers = format.mipmaps = 1;
	format.usage_bits = RenderingDevice::TEXTURE_USAGE_CAN_COPY_FROM_BIT;
	return device.texture_create(format, RenderingDevice::TextureView());
}

TEST_CASE("[R01][TextureAsyncAPI] staging flush preserves every tile and delivers once") {
	TextureAPIDriver driver;
	RenderingDevice device;
	TextureAPIScope scope(device);
	callbacks = 0;
	received.clear();
	REQUIRE(TestFrameWaitAccess::prepare_texture_api(device, driver) == OK);
	CHECK(driver.begins == 1);
	const RID texture = scope.keep(create_api_texture(device));
	REQUIRE(texture.is_valid());
	REQUIRE(device.texture_get_data_async(texture, 0, callable_mp_static(receive)) == OK);
	CHECK(callbacks == 0);
	CHECK(driver.queue_calls == 3);
	CHECK(driver.copies == 3);
	REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
	CHECK(driver.queue_calls == 4);
	CHECK(driver.copies == 4);
	CHECK(driver.waits == 4);
	CHECK(driver.invalid_texture_copies == 0);
	CHECK(callbacks == 1);
	REQUIRE(received.size() == 64);
	for (int i = 0; i < 64; ++i) {
		CHECK(received[i] == i + 1);
	}
	CHECK(TestFrameWaitAccess::repeat_texture_drain(device) == OK);
	CHECK(callbacks == 1);
}

static RenderingDevice *free_texture_device = nullptr;
static RID free_texture_target;
static int free_texture_callbacks = 0;
static void free_target_texture(PackedByteArray) {
	++free_texture_callbacks;
	free_texture_device->free_rid(free_texture_target);
}

TEST_CASE("[R01][TextureAsyncAPI] another callback freeing target refuses texture continuation") {
	TextureAPIDriver driver;
	RenderingDevice device;
	TextureAPIScope scope(device);
	callbacks = free_texture_callbacks = 0;
	REQUIRE(TestFrameWaitAccess::prepare_texture_api(device, driver) == OK);
	const RID trigger = scope.keep(create_api_texture(device, 4));
	const RID target = scope.keep(create_api_texture(device));
	REQUIRE(trigger.is_valid());
	REQUIRE(target.is_valid());
	free_texture_device = &device;
	free_texture_target = target;
	REQUIRE(device.texture_get_data_async(trigger, 0, callable_mp_static(free_target_texture)) == OK);
	ERR_PRINT_OFF;
	const Error result = device.texture_get_data_async(target, 0, callable_mp_static(receive));
	ERR_PRINT_ON;
	free_texture_device = nullptr;
	free_texture_target = RID();
	CHECK(result == ERR_DOES_NOT_EXIST);
	CHECK(free_texture_callbacks == 1);
	CHECK_FALSE(device.texture_is_valid(target));
	CHECK(callbacks == 0);
	REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
	CHECK(callbacks == 0);
	CHECK(driver.invalid_texture_copies == 0);
}

TEST_CASE("[R01][TextureAsyncAPI] prefix map failure never publishes partial success") {
	TextureAPIDriver driver;
	RenderingDevice device;
	TextureAPIScope scope(device);
	callbacks = 0;
	REQUIRE(TestFrameWaitAccess::prepare_texture_api(device, driver) == OK);
	const RID texture = scope.keep(create_api_texture(device));
	REQUIRE(texture.is_valid());
	driver.fail_map_at = driver.maps + 1;
	ERR_PRINT_OFF;
	const Error result = device.texture_get_data_async(texture, 0, callable_mp_static(receive));
	ERR_PRINT_ON;
	CHECK(result == ERR_CANT_ACQUIRE_RESOURCE);
	CHECK(callbacks == 0);
	driver.fail_map_at = 0;
	REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
	CHECK(callbacks == 0);
}

// Real allocator refusal after the first staged tile must not leak anonymous
// frame rows across successful ordinary frame recycling. A later healthy API
// request also proves failed operations never acquire a late success callback.
TEST_CASE("[R01][TextureAsyncAPI][TextureAsyncUnpublishedTail] allocator failure rolls back only unpublished texture rows across frames") {
	TextureAPIDriver driver;
	RenderingDevice device;
	TextureAPIScope scope(device);
	callbacks = 0;
	received.clear();
	REQUIRE(TestFrameWaitAccess::prepare_texture_api(device, driver) == OK);
	const RID texture = scope.keep(create_api_texture(device));
	REQUIRE(texture.is_valid());
	TestFrameWaitAccess::texture_api_max_staging(device, 64);
	driver.allocation_observer = &device;
	for (int attempt = 0; attempt < 3; ++attempt) {
		driver.fail_next_buffer_create = true;
		ERR_PRINT_OFF;
		const Error error = device.texture_get_data_async(texture, 0, callable_mp_static(receive));
		ERR_PRINT_ON;
		CHECK(error == ERR_CANT_CREATE);
		CHECK(driver.failed_buffer_creates == attempt + 1);
		CHECK(driver.rows_at_failed_create == Vector3i(1, 1, 1)); // Original API staged one tile before actual growth refusal.
		CHECK(TestFrameWaitAccess::texture_api_staged_rows(device) == Vector3i());
		CHECK(TestFrameWaitAccess::texture_api_pending(device) == 0);
		CHECK(driver.copies == 0); // These rows were never published as graph copies.
		CHECK(callbacks == 0);
		REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
		CHECK(TestFrameWaitAccess::texture_api_staged_rows(device) == Vector3i());
		CHECK(callbacks == 0);
	}
	driver.allocation_observer = nullptr;
	TestFrameWaitAccess::texture_api_max_staging(device, 32);
	REQUIRE(device.texture_get_data_async(texture, 0, callable_mp_static(receive)) == OK);
	CHECK(callbacks == 0);
	REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
	CHECK(callbacks == 1);
	REQUIRE(received.size() == 64);
	for (int i = 0; i < 64; ++i) {
		CHECK(received[i] == i + 1);
	}
	CHECK(driver.copies == 4);
	CHECK(TestFrameWaitAccess::texture_api_staged_rows(device) == Vector3i());
	CHECK(TestFrameWaitAccess::texture_api_pending(device) == 0);
	CHECK(TestFrameWaitAccess::repeat_texture_drain(device) == OK);
	CHECK(callbacks == 1);
}

// The first request fills the original staging block. The second request
// flushes it before staging any local row, so its old nonzero index must rebase.
TEST_CASE("[R01][TextureAsyncAPI][TextureAsyncZeroPrefixFlush] foreign request flush before first local tile rebases the actual segment") {
	TextureAPIDriver driver;
	RenderingDevice device;
	TextureAPIScope scope(device);
	callbacks = 0;
	received.clear();
	REQUIRE(TestFrameWaitAccess::prepare_texture_api(device, driver) == OK);
	const RID first = scope.keep(create_api_texture(device, 4));
	const RID second = scope.keep(create_api_texture(device, 8));
	REQUIRE(first.is_valid());
	REQUIRE(second.is_valid());
	REQUIRE(device.texture_get_data_async(first, 0, callable_mp_static(receive)) == OK);
	CHECK(callbacks == 0);
	REQUIRE(device.texture_get_data_async(second, 0, callable_mp_static(receive)) == OK);
	CHECK(callbacks == 1);
	REQUIRE(received.size() == 16);
	for (int i = 0; i < 16; ++i) {
		CHECK(received[i] == i + 1);
	}
	CHECK(driver.invalid_texture_copies == 0);
	REQUIRE(TestFrameWaitAccess::finish_texture_api(device) == OK);
	CHECK(callbacks == 2);
	REQUIRE(received.size() == 64);
	for (int i = 0; i < 64; ++i) {
		CHECK(received[i] == i + 1);
	}
	CHECK(driver.copies == 5);
	CHECK(driver.invalid_texture_copies == 0);
	CHECK(TestFrameWaitAccess::texture_api_staged_rows(device) == Vector3i());
	CHECK(TestFrameWaitAccess::texture_api_pending(device) == 0);
	CHECK(TestFrameWaitAccess::repeat_texture_drain(device) == OK);
	CHECK(callbacks == 2);
}

TEST_CASE("[R01][FrameWait] failed fence preserves requests and retry delivers once") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	received = PackedByteArray();
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	CHECK(device._stall_for_frame(0) == ERR_TIMEOUT);
	device._execute_frame(false);
	CHECK(TestFrameWaitAccess::signaled(device));
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	CHECK(driver.maps == 0);
	CHECK(driver.unmaps == 0);
	CHECK(callbacks == 0);
	driver.result = OK;
	CHECK(device._stall_for_frame(0) == OK);
	CHECK_FALSE(TestFrameWaitAccess::signaled(device));
	CHECK(TestFrameWaitAccess::pending(device) == 0);
	CHECK(driver.maps == 1);
	CHECK(driver.unmaps == 1);
	CHECK(callbacks == 1);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	CHECK(driver.waits == 2);
	TestFrameWaitAccess::detach(device);
	REQUIRE(received.size() == 4);
	CHECK(received[0] == 1);
	CHECK(received[3] == 4);
}

TEST_CASE("[R01][FrameWait] failed wait stops frame reset and flush") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	CHECK(device._begin_frame() == ERR_TIMEOUT);
	CHECK(driver.resets == 0);
	CHECK(device._flush_and_stall_for_all_frames() == ERR_TIMEOUT);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	CHECK(TestFrameWaitAccess::signaled(device));
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	CHECK(TestFrameWaitAccess::disposal_pending(device));
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] failed staging wait preserves charged blocks") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	CHECK(TestFrameWaitAccess::stage(device, true) == ERR_TIMEOUT);
	CHECK(TestFrameWaitAccess::staging_retained(device));
	CHECK(TestFrameWaitAccess::stage(device, false) == ERR_TIMEOUT);
	CHECK(TestFrameWaitAccess::staging_retained(device));
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	CHECK(TestFrameWaitAccess::disposal_pending(device));
	CHECK(callbacks == 0);
	CHECK(driver.maps == 0);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] failed epoch rejects new readbacks and staging reuse") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	CHECK(device._stall_for_frame(0) == ERR_TIMEOUT);
	TestFrameWaitAccess::age_staging(device);
	CHECK(TestFrameWaitAccess::allocate_staging(device) == ERR_TIMEOUT);
	CHECK(TestFrameWaitAccess::staging_retained(device));
	CHECK(device.buffer_get_data_async(RID(), callable_mp_static(receive)) == ERR_TIMEOUT);
	CHECK(device.texture_get_data_async(RID(), 0, callable_mp_static(receive)) == ERR_TIMEOUT);
	CHECK(device.buffer_clear(RID(), 0, 4) == ERR_TIMEOUT);
	CHECK(device.buffer_copy(RID(), RID(), 0, 0, 4) == ERR_TIMEOUT);
	const auto count = device.get_frames_drawn();
	const auto frame = TestFrameWaitAccess::frame_index(device);
	ERR_PRINT_OFF;
	device.swap_buffers(false);
	device.swap_buffers(false);
	ERR_PRINT_ON;
	CHECK(device.get_frames_drawn() == count);
	CHECK(TestFrameWaitAccess::frame_index(device) == frame);
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	driver.result = OK;
	reentrant_device = &device;
	reentrant_result = OK;
	CHECK(device._stall_for_frame(0) == OK);
	reentrant_device = nullptr;
	CHECK(reentrant_result == ERR_TIMEOUT);
	CHECK(reentrant_begin_result == ERR_BUSY);
	CHECK(callbacks == 1);
	CHECK(TestFrameWaitAccess::pending(device) == 0);
	// Observing the old fence alone does not reopen recording before begin_frame.
	CHECK(device.buffer_get_data_async(RID(), callable_mp_static(receive)) == ERR_TIMEOUT);
	CHECK(device.texture_get_data_async(RID(), 0, callable_mp_static(receive)) == ERR_TIMEOUT);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] healthy callback cannot reopen its draining frame") {
	Driver driver;
	driver.result = OK;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	reentrant_device = &device;
	reentrant_result = OK;
	reentrant_begin_result = OK;
	CHECK(device._stall_for_frame(0) == OK);
	reentrant_device = nullptr;
	CHECK(reentrant_result == ERR_BUSY);
	CHECK(reentrant_begin_result == ERR_BUSY);
	CHECK(driver.resets == 0);
	CHECK(callbacks == 1);
	CHECK(TestFrameWaitAccess::pending(device) == 0);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] previous slot retry preserves the active recording slot") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	TestFrameWaitAccess::previous_slot_fixture(device);
	CHECK(TestFrameWaitAccess::retry_previous(device) == ERR_TIMEOUT);
	const auto count = device.get_frames_drawn();
	ERR_PRINT_OFF;
	device.swap_buffers(false);
	device.swap_buffers(false);
	ERR_PRINT_ON;
	CHECK(TestFrameWaitAccess::frame_index(device) == 1);
	CHECK(device.get_frames_drawn() == count);
	CHECK(driver.resets == 0);
	CHECK(callbacks == 0);
	driver.result = OK;
	CHECK(TestFrameWaitAccess::retry_previous(device) == OK);
	CHECK(callbacks == 1);
	CHECK(TestFrameWaitAccess::frame_index(device) == 1);
	CHECK(device.get_frames_drawn() == count);
	CHECK(TestFrameWaitAccess::retry_previous(device) == OK);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] texture wait error retains its exact callback batch") {
	Driver driver;
	RenderingDevice device;
	callbacks = 0;
	received = PackedByteArray();
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	TestFrameWaitAccess::use_texture_request(device, callable_mp_static(receive));
	CHECK(device._stall_for_frame(0) == ERR_TIMEOUT);
	CHECK(TestFrameWaitAccess::pending_texture(device) == 1);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	driver.result = OK;
	reentrant_device = &device;
	CHECK(device._stall_for_frame(0) == OK);
	reentrant_device = nullptr;
	CHECK(reentrant_result == ERR_TIMEOUT);
	CHECK(reentrant_begin_result == ERR_BUSY);
	CHECK(TestFrameWaitAccess::pending_texture(device) == 0);
	CHECK(driver.maps == 1);
	CHECK(driver.unmaps == 1);
	CHECK(callbacks == 1);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::detach(device);
	REQUIRE(received.size() == 4);
	CHECK(received[0] == 1);
	CHECK(received[3] == 4);
}

#ifdef MODULE_SKINNED_MESH_CAPTURE_TESTS_ENABLED
TEST_CASE("[P01][R01] Image collector rejects a texture map failure after RD releases its callback") {
	Driver driver;
	driver.result = OK;
	driver.map_failure = true;
	RenderingDevice device;
	SkinnedMeshCaptureTestImageCollector collector;
	Callable callback;
	REQUIRE(collector.reserve(0, callback) == OK);
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	TestFrameWaitAccess::use_texture_request(device, callback);
	callback = Callable();
	collector.close();
	CHECK_FALSE(collector.drained());
	ERR_PRINT_OFF;
	CHECK(device._stall_for_frame(0) == OK);
	ERR_PRINT_ON;
	CHECK(driver.maps == 1);
	CHECK(driver.unmaps == 0);
	CHECK(TestFrameWaitAccess::pending_texture(device) == 0);
	PackedByteArray output;
	CHECK(collector.copy(0, output) == ERR_UNAVAILABLE);
	CHECK(collector.drained());
	CHECK_FALSE(collector.poisoned());
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[P01][R01] Readback collector rejects a buffer map failure after RD releases its callback") {
	Driver driver;
	driver.result = OK;
	driver.map_failure = true;
	RenderingDevice device;
	SkinnedMeshCaptureTestReadbackCollector collector(1, 2, false);
	const SkinnedMeshCaptureTestReadbackIdentity id{ 1, 2, 3, 40, 5, 6, 7, 8, 9, 0, false };
	Callable callback;
	REQUIRE(collector.reserve(id, callback) == OK);
	REQUIRE(collector.mark_enqueued(id) == OK);
	TestFrameWaitAccess::attach(device, driver, callback);
	callback = Callable();
	collector.close();
	CHECK_FALSE(collector.drained());
	ERR_PRINT_OFF;
	CHECK(device._stall_for_frame(0) == OK);
	ERR_PRINT_ON;
	CHECK(driver.maps == 1);
	CHECK(driver.unmaps == 0);
	CHECK(TestFrameWaitAccess::pending(device) == 0);
	PackedByteArray output;
	CHECK(collector.copy_completed(id, output) == ERR_INVALID_DATA);
	CHECK(collector.poisoned());
	CHECK(collector.drained());
	TestFrameWaitAccess::detach(device);
}
#endif

TEST_CASE("[R01][FrameWait] segmented result retains prefix until one exact final callback") {
	Driver driver;
	driver.result = OK;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::split_first_segment(device);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 0);
	CHECK(result->completed_size == 2);
	CHECK_FALSE(result->delivered);
	TestFrameWaitAccess::next_segment(device, result, callable_mp_static(receive));
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	CHECK(result->completed_size == 4);
	CHECK(result->delivered);
	CHECK(result->error == OK);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::detach(device);
	REQUIRE(received.size() == 4);
	CHECK(received[0] == 1);
	CHECK(received[3] == 4);
}

TEST_CASE("[R01][FrameWait] incomplete or failed result never publishes a success callback") {
	for (int failure = 0; failure < 4; failure++) {
		Driver driver;
		driver.result = OK;
		RenderingDevice device;
		callbacks = 0;
		TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
		const auto result = TestFrameWaitAccess::split_first_segment(device);
		CHECK(device._stall_for_frame(0) == OK);
		const uint32_t offset = failure == 0 ? 1 : failure == 1 ? 3
																: 2;
		const uint32_t size = failure == 2 ? 1 : 2;
		TestFrameWaitAccess::next_segment(device, result, callable_mp_static(receive), offset, size);
		driver.map_failure = failure == 3;
		ERR_PRINT_OFF;
		CHECK(device._stall_for_frame(0) == OK);
		ERR_PRINT_ON;
		CHECK(result->error == (failure == 3 ? ERR_CANT_ACQUIRE_RESOURCE : ERR_INVALID_DATA));
		CHECK_FALSE(result->delivered);
		CHECK(callbacks == 0);
		CHECK(device._stall_for_frame(0) == OK);
		CHECK(callbacks == 0);
		TestFrameWaitAccess::detach(device);
	}
}

TEST_CASE("[R01][FrameWait] queue failure cannot reset or replay a readback frame") {
	for (bool partial_issue : { false, true }) {
		Driver driver;
		driver.result = OK;
		driver.native_issued = partial_issue;
		RenderingDevice device;
		callbacks = 0;
		TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
		const auto result = TestFrameWaitAccess::prepare_issue(device);
		TestFrameWaitAccess::add_idle_slot(device);
		CHECK(device._end_frame() == OK);
		CHECK(result->copies[0].mapping_sealed);
		CHECK(result->copies[0].mapping == RenderingDeviceGraph::RecordMappingState::Recorded);
		CHECK(result->copies[0].command_slot == 0);
		CHECK(result->copies[0].command_buffer == RenderingDeviceDriver::CommandBufferID(11));
		CHECK_FALSE(result->copies[0].issue_attempted);
		CHECK(device._execute_frame(false) == ERR_OUT_OF_MEMORY);
		CHECK(result->copies[0].issue_attempted);
		CHECK(result->copies[0].queue_error == ERR_OUT_OF_MEMORY);
		CHECK(result->copies[0].issue_report.native_code == -731);
		CHECK(result->copies[0].issue_report.issued == partial_issue);
		CHECK(result->error == ERR_OUT_OF_MEMORY);
		CHECK(device._begin_frame() == ERR_OUT_OF_MEMORY);
		CHECK(device._flush_and_stall_for_all_frames() == ERR_OUT_OF_MEMORY);
		CHECK(device._stall_for_frame(0) == ERR_OUT_OF_MEMORY);
		CHECK(device.buffer_get_data_async(RID(), callable_mp_static(receive)) == ERR_OUT_OF_MEMORY);
		ERR_PRINT_OFF;
		device.swap_buffers(false);
		device.submit();
		ERR_PRINT_ON;
		CHECK(driver.queue_calls == 1);
		CHECK(TestFrameWaitAccess::frame_index(device) == 0);
		CHECK(device.get_frames_drawn() == 0);
		CHECK(driver.resets == 0);
		CHECK(driver.maps == 0);
		CHECK(callbacks == 0);
		CHECK(TestFrameWaitAccess::pending(device) == 1);
		CHECK(TestFrameWaitAccess::disposal_pending(device));
		CHECK_FALSE(TestFrameWaitAccess::signaled(device));
		TestFrameWaitAccess::detach(device);
	}
}

TEST_CASE("[R01][FrameWait] failed graph seal cannot issue or map its queued readback") {
	Driver driver;
	driver.result = OK;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::prepare_issue(device, false);
	CHECK(device._flush_and_stall_for_all_frames() == FAILED);
	CHECK(result->error == FAILED);
	CHECK(result->copies[0].mapping_sealed);
	CHECK(result->copies[0].mapping == RenderingDeviceGraph::RecordMappingState::Failed);
	CHECK_FALSE(result->copies[0].issue_attempted);
	CHECK(device._begin_frame() == FAILED);
	CHECK(driver.queue_calls == 0);
	CHECK(driver.resets == 0);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] successful readback issue remains tied to its original graph") {
	Driver driver;
	driver.result = OK;
	driver.queue_result = OK;
	driver.native_issued = true;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::prepare_issue(device);
	CHECK(device._end_frame() == OK);
	CHECK(device._execute_frame(false) == OK);
	CHECK(result->copies[0].issue_attempted);
	CHECK(result->copies[0].queue_error == OK);
	CHECK(result->copies[0].issue_report.submission_serial == 23);
	CHECK(result->copies[0].command_buffer == RenderingDeviceDriver::CommandBufferID(11));
	CHECK(callbacks == 0);
	// The flush observes the already-issued fence; it must not reissue it.
	CHECK(device._flush_and_stall_for_all_frames(false) == OK);
	CHECK(driver.queue_calls == 1);
	CHECK(callbacks == 1);
	TestFrameWaitAccess::invalidate_graph(device);
	CHECK(result->copies[0].mapping == RenderingDeviceGraph::RecordMappingState::Recorded);
	CHECK(result->copies[0].issue_report.submission_serial == 23);
	CHECK(driver.queue_calls == 1);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] present failure never replaces a command slot report") {
	Driver driver;
	driver.result = OK;
	driver.queue_result = OK;
	driver.native_issued = true;
	driver.fail_present = true;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::prepare_issue(device);
	TestFrameWaitAccess::separate_present(device);
	CHECK(device._end_frame() == OK);
	CHECK(device._execute_frame(true) == ERR_UNAVAILABLE);
	CHECK(result->error == ERR_UNAVAILABLE);
	CHECK(result->copies[0].queue_error == OK);
	CHECK(result->copies[0].issue_report.error == OK);
	CHECK(result->copies[0].issue_report.native_code == 0);
	CHECK(TestFrameWaitAccess::present_report(device).error == ERR_UNAVAILABLE);
	CHECK(TestFrameWaitAccess::present_report(device).native_code == -731);
	CHECK(TestFrameWaitAccess::signaled(device));
	CHECK(device._stall_for_frame(0) == ERR_UNAVAILABLE);
	CHECK(device._begin_frame() == ERR_UNAVAILABLE);
	CHECK(driver.queue_calls == 2);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] split issue preserves earlier call report and unattempted suffix") {
	Driver driver;
	driver.result = OK;
	driver.queue_result = OK;
	driver.native_issued = true;
	driver.fail_call = 2;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::prepare_issue(device);
	TestFrameWaitAccess::seal_split_readbacks(device);
	CHECK(device._execute_frame(false) == ERR_OUT_OF_MEMORY);
	CHECK(driver.queue_calls == 2);
	CHECK(result->copies.size() == 3);
	CHECK(result->copies[0].command_slot == 0);
	CHECK(result->copies[0].issue_attempted);
	CHECK(result->copies[0].queue_error == OK);
	CHECK(result->copies[0].issue_report.native_code == 0);
	CHECK(result->copies[0].issue_report.calls[0].issue == RenderingDeviceDriver::IssueFact::IssuedUnknown);
	CHECK(result->copies[1].command_slot == 1);
	CHECK(result->copies[1].issue_attempted);
	CHECK(result->copies[1].queue_error == ERR_OUT_OF_MEMORY);
	CHECK(result->copies[1].issue_report.native_code == -731);
	CHECK(result->copies[1].issue_report.calls[0].issue == RenderingDeviceDriver::IssueFact::IssuedUnknown);
	CHECK(result->copies[2].command_slot == 2);
	CHECK_FALSE(result->copies[2].issue_attempted);
	CHECK(result->copies[2].issue_report.calls.is_empty());
	CHECK(result->error == ERR_OUT_OF_MEMORY);
	CHECK(device._execute_frame(false) == ERR_OUT_OF_MEMORY);
	CHECK(device._flush_and_stall_for_all_frames(false) == ERR_OUT_OF_MEMORY);
	CHECK(driver.queue_calls == 2);
	CHECK(driver.maps == 0);
	CHECK(callbacks == 0);
	CHECK(TestFrameWaitAccess::pending(device) == 1);
	CHECK(TestFrameWaitAccess::disposal_pending(device));
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] reused native slot cannot overwrite an earlier graph issue") {
	struct ReuseDriver : Driver {
		void buffer_free(BufferID p_buffer) override {
			CHECK(p_buffer == BufferID(61));
		}
	} driver;
	driver.result = OK;
	driver.queue_result = OK;
	driver.native_issued = true;
	RenderingDevice device;
	callbacks = 0;
	TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
	const auto result = TestFrameWaitAccess::prepare_issue(device, true, 2);
	TestFrameWaitAccess::split_first_segment(device);
	CHECK(device._end_frame() == OK);
	CHECK(device._execute_frame(false) == OK);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 0);
	CHECK(result->copies[0].issue_report.submission_serial == 23);
	// Reuse must open a fresh RD epoch, including its command issue cursor.
	REQUIRE(device._begin_frame() == OK);
	TestFrameWaitAccess::next_segment(device, result, callable_mp_static(receive));
	TestFrameWaitAccess::record_next_graph(device);
	CHECK(device._end_frame() == OK);
	CHECK(device._execute_frame(false) == OK);
	CHECK(result->copies.size() == 2);
	CHECK(result->copies[0].command_buffer == result->copies[1].command_buffer);
	CHECK(result->copies[0].command_slot == result->copies[1].command_slot);
	CHECK(result->copies[0].handle.graph_frame != result->copies[1].handle.graph_frame);
	CHECK(result->copies[0].issue_report.submission_serial == 23);
	CHECK(result->copies[1].issue_report.submission_serial == 24);
	CHECK(device._stall_for_frame(0) == OK);
	CHECK(callbacks == 1);
	CHECK(result->completed_size == 4);
	CHECK(result->error == OK);
	TestFrameWaitAccess::detach(device);
}

TEST_CASE("[R01][FrameWait] native pool reset and primary begin failure close admission immediately") {
	for (bool reset_failure : { false, true }) {
		Driver driver;
		driver.result = OK;
		driver.reset_result = !reset_failure;
		driver.begin_result = reset_failure;
		RenderingDevice device;
		callbacks = 0;
		TestFrameWaitAccess::attach(device, driver, callable_mp_static(receive));
		const auto result = TestFrameWaitAccess::prepare_issue(device);
		ERR_PRINT_OFF;
		CHECK(device._begin_frame() == FAILED);
		ERR_PRINT_ON;
		CHECK(result->error == FAILED);
		const auto count = device.get_frames_drawn();
		CHECK(device._begin_frame() == FAILED);
		CHECK(device._end_frame() == FAILED);
		CHECK(device._execute_frame(false) == FAILED);
		CHECK(device._flush_and_stall_for_all_frames() == FAILED);
		CHECK(device.buffer_get_data_async(RID(), callable_mp_static(receive)) == FAILED);
		CHECK(driver.resets == 1);
		CHECK(driver.begins == (reset_failure ? 0 : 1));
		CHECK(driver.queue_calls == 0);
		CHECK(driver.maps == 0);
		CHECK(callbacks == 0);
		CHECK(device.get_frames_drawn() == count);
		CHECK(TestFrameWaitAccess::pending(device) == 1);
		CHECK(TestFrameWaitAccess::disposal_pending(device));
		TestFrameWaitAccess::detach(device);
	}
}

} //namespace TestRenderingDeviceFrameWait

TEST_CASE("[R01][FrameWait] ordinary advance retries an early native wait before rotating again") {
	TestFrameWaitAccess::busy_ordinary_advance_retries_same_slot();
}

TEST_CASE("[SceneTree][R01][FrameWait] ordinary draw retries its pending frame before advancing renderer state") {
	TestFrameWaitAccess::busy_ordinary_advance_retries_same_slot(true);
}

TEST_CASE("[SceneTree][R01][FrameWait] pending ordinary draw preserves real issue wait and native errors") {
	SUBCASE("Issue failure") { TestFrameWaitAccess::busy_ordinary_advance_retries_same_slot(true, 1); }
	SUBCASE("Fence wait failure") { TestFrameWaitAccess::busy_ordinary_advance_retries_same_slot(true, 2); }
	SUBCASE("Native completion failure") { TestFrameWaitAccess::busy_ordinary_advance_retries_same_slot(true, 3); }
}

TEST_CASE("[R01][FrameWait] actual fence Busy remains an error during ordinary frame advance") {
	TestFrameWaitAccess::ordinary_fence_busy_reports_error();
}

TEST_CASE("[RenderingDevice][BUG-92] synchronous readback resumes pending frame advance and distinguishes transient busy from real fence errors") {
	TestFrameWaitAccess::synchronous_readback_resumes_pending_frame();
}

TEST_CASE("[RenderingDevice][BUG-110] synchronous readback closes ordinary disposal and closed-graph gaps without stealing owned continuations") {
	TestFrameWaitAccess::synchronous_readback_bug110_gaps();
}

TEST_CASE("[RenderingDevice][BUG-115] blocking _stall_for_frame waits on hidden reports and ticket serials and resource creation resumes pending frame advance") {
	TestFrameWaitAccess::bug115_blocking_stall_and_resource_creation();
}

TEST_CASE("[RenderingDevice][BUG-118] transfer worker hidden reports retain frame observer across worker fence recycle") {
	TestFrameWaitAccess::bug118_transfer_worker_hidden_report_retains_observer();
}

TEST_CASE("[RenderingDevice][BUG-119A] draw_list_end blocks on _thread_safe_ and closes production output reads cleanly") {
	TestFrameWaitAccess::bug119a_draw_list_end_blocks_on_thread_safe();
}

TEST_CASE("[RenderingDevice][BUG-119B] unknown ticket fails blocking poll, unsubmitted worker returns unavailable, and known hidden report retains observer") {
	TestFrameWaitAccess::bug119b_unknown_ticket_known_hidden_and_unsubmitted_worker();
}

TEST_CASE("[RenderingDevice][BUG-125] fence_recycle marks chain_reports source_owner_returned before Phase 4 ERR_BUSY") {
	TestFrameWaitAccess::bug125_fence_recycle_marks_chain_reports_returned_before_phase4_busy();
}

TEST_CASE("[SceneTree][RenderingDevice][BUG-128A] flush_command_queue_only skips pump_qualification_frame_if_idle while sync triggers it") {
	TestFrameWaitAccess::bug128a_flush_command_queue_only_skips_qualification_pump();
}

TEST_CASE("[RenderingDevice][BUG-175A] transient ERR_BUSY propagates cleanly without false fatal fence errors and ordinary entrypoints resume ready") {
	TestFrameWaitAccess::bug175a_transient_busy_uniform_set_and_ensure_ready();
}

TEST_CASE("[RenderingDevice][BUG-174] has_pending_production_frame_maintenance reports accurate atomic state cross-thread") {
	TestFrameWaitAccess::bug174_thread_safe_pending_production_maintenance();
}
