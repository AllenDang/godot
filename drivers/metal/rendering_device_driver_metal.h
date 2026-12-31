/**************************************************************************/
/*  rendering_device_driver_metal.h                                       */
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

#include "core/object/worker_thread_pool.h"
#include "core/templates/hash_set.h"
#include "core/templates/paged_allocator.h"
#include "drivers/metal/metal_allocator.h"
#include "drivers/metal/metal_device_profile.h"
#include "drivers/metal/metal_objects_shared.h"
#include "servers/rendering/rendering_device_driver.h"

#include <Metal/Metal.hpp>

#include <atomic>
#include <optional>
#include <shared_mutex>
#include <variant>

class RenderingShaderContainerFormatMetal;
class RenderingShaderContainerMetal;

#ifdef DEBUG_ENABLED
#ifndef _DEBUG
#define _DEBUG
#endif
#endif

class RenderingContextDriverMetal;

namespace MTL3 {
class MDCommandBuffer;
}
namespace MTL4 {
class MDCommandBuffer;
}

class API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) RenderingDeviceDriverMetal : public RenderingDeviceDriver {
	friend struct ShaderCacheEntry;
	friend class MTL3::MDCommandBuffer;
	friend class MTL4::MDCommandBuffer;
	friend class MDUniformSet;
#ifdef TESTS_ENABLED
	friend class TestMetalCompletionAccess;
	friend class TestQualificationMetalCallAccess;
#endif

	template <typename T>
	using Result = std::variant<T, Error>;

public:
	enum SyncMode {
		HazardTracking = 0,
		Barriers,
	};

#pragma mark - Generic

protected:
	struct CompletionRecord {
		std::atomic<bool> completed = false;
		std::atomic<bool> failed = false;
		std::atomic<bool> retired = false;
		std::atomic<int64_t> native_code = 0;
		uint64_t serial = 0;
		std::atomic<bool> fence_owned{ false };
		uint32_t observers = 0;
		// 1 ref for completion_records ownership + 1 ref for Metal's async addCompletedHandler.
		std::atomic<uint32_t> live_refs{ 2 };
		NS::SharedPtr<MTL::CommandBuffer> command_buffer;
	};
	static void publish_command_buffer_status(CompletionRecord *p_record, MTL::CommandBuffer *p_command_buffer);
	static void release_completion_record(CompletionRecord *p_record);

	std::atomic<uint64_t> next_native_call_serial{ 1 };
	std::atomic<uint32_t> open_command_buffers{ 0 };
	std::atomic<uint32_t> submitting_command_buffers{ 0 };
	uint64_t reserve_native_call_serials(uint32_t p_count);
	static thread_local uint64_t active_native_serial;
	static thread_local uint32_t active_native_serial_count;
	Mutex completion_records_mutex;
	LocalVector<CompletionRecord *> completion_records;
	static thread_local LocalVector<CompletionRecord *> *active_completion_records;
	static thread_local uint32_t *active_native_issue_count;
	CompletionRecord *register_completion_record(MTL::CommandBuffer *p_command_buffer, uint64_t p_serial, bool p_collection_locked = false, bool p_independent_source = false);
	bool completion_records_complete(const LocalVector<CompletionRecord *> &p_records) const;
	bool completion_records_failed(const LocalVector<CompletionRecord *> &p_records, int64_t &r_native_code) const;
	void retire_completion_records(const LocalVector<CompletionRecord *> &p_records);
	void drain_completion_records();

	RenderingContextDriverMetal *context_driver = nullptr;
	RenderingContextDriver::Device context_device;
	MTL::Device *device = nullptr;
	MetalAllocator *allocator = nullptr;

	uint32_t _frame_count = 1;
	/// frame_index is a cyclic counter derived from the current frame number modulo frame_count,
	/// cycling through values from 0 to frame_count - 1
	uint32_t _frame_index = 0;
	uint32_t _frames_drawn = 0;

	MetalDeviceProperties *device_properties = nullptr;
	MetalDeviceProfile device_profile;
	RenderingShaderContainerFormatMetal *shader_container_format = nullptr;
	PixelFormats *pixel_formats = nullptr;
	std::unique_ptr<MDResourceCache> resource_cache;

	RDD::Capabilities capabilities;
	RDD::MultiviewCapabilities multiview_capabilities;
	RDD::FragmentShadingRateCapabilities fsr_capabilities;
	RDD::FragmentDensityMapCapabilities fdm_capabilities;

public:
	enum class PipelineCacheMode {
		DISABLED,
		RELEASE_AFTER_WARMUP,
		PERSIST,
	};

protected:
#if defined(IOS_ENABLED)
	static constexpr uint32_t ARCHIVE_WARMUP_IDLE_FRAMES = 30;
	static constexpr uint32_t ARCHIVE_WARMUP_MIN_FRAMES = 6;
	static constexpr uint32_t ARCHIVE_WARMUP_MAX_FRAMES = 900;
#else
	static constexpr uint32_t ARCHIVE_WARMUP_IDLE_FRAMES = 12;
	static constexpr uint32_t ARCHIVE_WARMUP_MIN_FRAMES = 6;
	static constexpr uint32_t ARCHIVE_WARMUP_MAX_FRAMES = 120;
#endif
	// Tight 4 GB iOS clean AOT warm boot (zero newly compiled pipelines): drop
	// read-only MTLBinaryArchives promptly so they don't overlap scene capture.
	static constexpr uint32_t ARCHIVE_WARMUP_IDLE_FRAMES_4GB_IOS_CLEAN = 4;
	static constexpr uint32_t ARCHIVE_WARMUP_MAX_FRAMES_4GB_IOS_CLEAN = 30;
#if defined(IOS_ENABLED)
	static constexpr uint32_t ARCHIVE_REOPEN_COOLDOWN_FRAMES = 60;
#else
	static constexpr uint32_t ARCHIVE_REOPEN_COOLDOWN_FRAMES = 30;
#endif
	static constexpr uint32_t ARCHIVE_WARMUP_MAX_PIPELINES = 512;
	static constexpr uint32_t ARCHIVE_WARMUP_MAX_COMPUTE_PIPELINES = 64;
	static constexpr uint64_t ARCHIVE_MAX_BYTES_DEFAULT = 64ull * 1024ull * 1024ull;
	static constexpr uint64_t ARCHIVE_MAX_BYTES_4GB_IOS = 16ull * 1024ull * 1024ull;
	static constexpr uint64_t ARCHIVE_MAX_DISK_BYTES = ARCHIVE_MAX_BYTES_DEFAULT;
	static constexpr uint32_t ARCHIVE_MAX_ENTRIES = 4096;
	static constexpr uint32_t COMPUTE_ARCHIVE_MAX_PIPELINES = 4096;
	static constexpr uint64_t COMPUTE_ARCHIVE_MAX_DISK_BYTES = 128ull * 1024ull * 1024ull;
#if defined(IOS_ENABLED)
	static constexpr uint32_t COMPUTE_ARCHIVE_FLUSH_IDLE_FRAMES = 30;
	static constexpr uint32_t COMPUTE_ARCHIVE_WARMUP_MAX_FRAMES = 900;
#else
	static constexpr uint32_t COMPUTE_ARCHIVE_FLUSH_IDLE_FRAMES = 12;
	static constexpr uint32_t COMPUTE_ARCHIVE_WARMUP_MAX_FRAMES = 120;
#endif
	static constexpr uint32_t PERSIST_ARCHIVE_FLUSH_IDLE_FRAMES = 15;

	Mutex archive_mutex;
	// Serializes disk serializeToURL() flushes across both render and compute archives
	// and across all RenderingDeviceDriverMetal instances in this process so two archive
	// serialization buffers or cache writes never overlap on disk or in host RAM (BUG-231 / DEF-074).
	// Strict lock order: archive_disk_flush_mutex -> archive_serialize_mutex -> compute_archive_serialize_mutex -> *_mutex.
	static Mutex archive_disk_flush_mutex;
	std::shared_mutex archive_serialize_mutex;
	static constexpr uint32_t MAX_READONLY_ARCHIVE_LAYERS = 4;
	NS::SharedPtr<MTL::BinaryArchive> archive_readonly_layers[MAX_READONLY_ARCHIVE_LAYERS];
	uint32_t archive_readonly_count = 0;
	uint32_t archive_write_layer_index = 0;
	NS::SharedPtr<MTL::BinaryArchive> archive;
	struct RecordedRenderArchiveEntry {
		uint64_t pipeline_key_hash = 0;
		NS::SharedPtr<MTL::RenderPipelineDescriptor> descriptor;
		CharString shader_name;
	};
	static constexpr uint32_t MAX_RECORDED_RENDER_ARCHIVE_ENTRIES = 1024;
	static constexpr uint32_t MAX_UNARCHIVABLE_RENDER_PIPELINE_KEYS = 4096;
	MTL::BinaryArchive *archive_recorded_owner = nullptr;
	LocalVector<RecordedRenderArchiveEntry> archive_recorded_entries;
	uint32_t archive_committed_entry_count = 0;
	String archive_committed_path;
	bool archive_recorded_overflowed = false;
	HashSet<uint64_t> unarchivable_render_pipeline_keys;
	std::atomic<bool> archive_active{ false };
	std::atomic<bool> archive_disk_enabled{ false };
	std::atomic<bool> archive_disk_write_disabled{ false };
	std::atomic<bool> archive_released_after_warmup{ false };
	std::atomic<bool> archive_ram_released{ false };
	std::atomic<uint32_t> archive_ram_released_frame{ 0 };
	std::atomic<bool> archive_tearing_down{ false };
	std::atomic<uint64_t> archive_layer_overflows{ 0 };
	std::atomic<bool> archive_summary_logged{ false };
	uint32_t archive_count = 0;
	uint32_t archive_added_pipelines = 0;
	uint32_t archive_added_compute_pipelines = 0;
	bool archive_dirty = false;
	std::atomic<bool> archive_dirty_flag{ false };
	std::atomic<uint32_t> archive_pending_flushes{ 0 };
	bool archive_loaded_from_disk = false;
	bool archive_activity_this_frame = false;
	uint32_t archive_idle_frames = 0;
	uint32_t archive_warmup_idle_frames = ARCHIVE_WARMUP_IDLE_FRAMES;
	uint32_t archive_warmup_min_frames = ARCHIVE_WARMUP_MIN_FRAMES;
	uint64_t archive_max_bytes = ARCHIVE_MAX_BYTES_DEFAULT;
	uint64_t compute_archive_max_disk_bytes = COMPUTE_ARCHIVE_MAX_DISK_BYTES;
	std::atomic<uint64_t> archive_rotations{ 0 };
	std::atomic<uint64_t> compute_archive_rotations{ 0 };
	uint32_t archive_open_frames = 0;
	std::atomic<uint64_t> archive_serialize_calls{ 0 };
	std::atomic<bool> archive_serialize_failure_warned{ false };
	std::atomic<bool> compute_archive_serialize_failure_warned{ false };
	PipelineCacheMode pipeline_cache_mode = PipelineCacheMode::RELEASE_AFTER_WARMUP;
	Mutex archive_task_mutex;
	LocalVector<WorkerThreadPool::TaskID> pending_archive_release_tasks;
	Mutex frag_compressed_shaders_mutex;
	HashSet<MDRenderShader *> frag_compressed_shaders;
	// DEV: When true, attempting to create a pipeline will fail if it cannot use the archive.
	bool archive_fail_on_miss = false;

	// Dedicated, lean, bounded compute MTL::BinaryArchive (BUG-189B / BUG-200):
	// Accelerates warmup compute PSOs and honors PipelineCacheMode::RELEASE_AFTER_WARMUP
	// by serializing and releasing the in-memory MTL::BinaryArchive after warmup without
	// lazy-reopening multi-GB archive heaps mid-gameplay, while keeping 256-entry LRU
	// PSO caches and zero exit RSS spike (BUG-155B).
	Mutex compute_archive_init_mutex;
	Mutex compute_archive_mutex;
	std::shared_mutex compute_archive_serialize_mutex;
	NS::SharedPtr<MTL::BinaryArchive> compute_archive_readonly_layers[MAX_READONLY_ARCHIVE_LAYERS];
	uint32_t compute_archive_readonly_count = 0;
	uint32_t compute_archive_write_layer_index = 0;
	NS::SharedPtr<MTL::BinaryArchive> compute_archive;
	std::atomic<bool> compute_archive_active{ false };
	std::atomic<bool> compute_archive_disk_enabled{ false };
	std::atomic<bool> compute_archive_disk_write_disabled{ false };
	std::atomic<bool> compute_archive_released_after_warmup{ false };
	std::atomic<bool> compute_archive_ram_released{ false };
	std::atomic<uint32_t> compute_archive_ram_released_frame{ 0 };
	std::atomic<uint64_t> compute_archive_layer_overflows{ 0 };
	uint32_t compute_archive_added_pipelines = 0;
	uint32_t compute_archive_idle_frames = 0;
	uint32_t compute_archive_open_frames = 0;
	bool compute_archive_activity_this_frame = false;
	uint64_t compute_archive_activity_epoch = 1;
	std::atomic<uint32_t> compute_archive_active_compiles{ 0 };
	bool compute_archive_dirty = false;
	bool compute_archive_loaded_from_disk = false;
	bool compute_archive_disk_backed = false;
	LocalVector<WorkerThreadPool::TaskID> pending_compute_archive_flush_tasks;

	// In-memory PSO caches keyed by immutable pipeline state so repeated
	// render_pipeline_create / compute_pipeline_create calls (e.g. per-frame
	// external particle output slot leases) reuse compiled MTL::*PipelineState
	// and MTL::DepthStencilState objects without invoking Metal compilation or
	// binary archive serialization. Evicted deterministically on shader_free,
	// vertex_format_free, and driver teardown.
	struct PipelineSpecConstKey {
		uint32_t constant_id = 0;
		uint32_t type = 0;
		uint32_t bits = 0;

		bool operator==(const PipelineSpecConstKey &p_rhs) const {
			return constant_id == p_rhs.constant_id && type == p_rhs.type && bits == p_rhs.bits;
		}
	};

	struct RenderPipelineBlendAttachmentKey {
		int32_t slot = -1;
		uint8_t enable_blend = 0;
		uint8_t src_color = 0;
		uint8_t dst_color = 0;
		uint8_t color_op = 0;
		uint8_t src_alpha = 0;
		uint8_t dst_alpha = 0;
		uint8_t alpha_op = 0;
		uint8_t write_mask = 0;

		bool operator==(const RenderPipelineBlendAttachmentKey &p_rhs) const {
			return slot == p_rhs.slot && enable_blend == p_rhs.enable_blend &&
					src_color == p_rhs.src_color && dst_color == p_rhs.dst_color && color_op == p_rhs.color_op &&
					src_alpha == p_rhs.src_alpha && dst_alpha == p_rhs.dst_alpha && alpha_op == p_rhs.alpha_op &&
					write_mask == p_rhs.write_mask;
		}
	};

	struct RenderPipelineCacheKey {
		uint64_t shader_id = 0;
		uint64_t vertex_format_id = 0;
		uint64_t frag_slot_remap_key = 0;
		uint32_t render_primitive = 0;
		uint32_t dynamic_state = 0;
		uint32_t color_format_count = 0;
		uint16_t color_formats[MAX_COLOR_ATTACHMENT_COUNT] = {};
		uint16_t depth_format = 0;
		uint16_t stencil_format = 0;
		uint32_t raster_flags = 0;
		uint32_t cull_mode = 0;
		uint32_t front_face = 0;
		uint32_t depth_bias_constant_bits = 0;
		uint32_t depth_bias_slope_bits = 0;
		uint32_t depth_bias_clamp_bits = 0;
		uint32_t patch_control_points = 0;
		uint32_t sample_count = 1;
		uint32_t msaa_flags = 0;
		uint32_t depth_stencil_flags = 0;
		uint32_t depth_compare_op = 0;
		uint32_t front_fail = 0;
		uint32_t front_pass = 0;
		uint32_t front_depth_fail = 0;
		uint32_t front_compare = 0;
		uint32_t front_compare_mask = 0;
		uint32_t front_write_mask = 0;
		uint32_t front_reference = 0;
		uint32_t back_fail = 0;
		uint32_t back_pass = 0;
		uint32_t back_depth_fail = 0;
		uint32_t back_compare = 0;
		uint32_t back_compare_mask = 0;
		uint32_t back_write_mask = 0;
		uint32_t back_reference = 0;
		uint32_t blend_const_bits[4] = {};
		LocalVector<RenderPipelineBlendAttachmentKey> blend_attachments;
		LocalVector<PipelineSpecConstKey> spec_constants;
		uint32_t cached_hash = 0;

		uint32_t hash() const { return cached_hash; }
		uint64_t hash64() const;
		bool operator==(const RenderPipelineCacheKey &p_rhs) const;
	};

	struct RenderPipelineCacheKeyHasher {
		static _FORCE_INLINE_ uint32_t hash(const RenderPipelineCacheKey &p_key) {
			return p_key.cached_hash;
		}
	};

	struct RenderPipelineCacheEntry {
		NS::SharedPtr<MTL::RenderPipelineState> state;
		NS::SharedPtr<MTL::DepthStencilState> depth_stencil;
		SampleCount sample_count = SampleCount1;
		MDRenderPipeline::RasterState raster_state;
		bool has_fragment = true;
		uint64_t last_used_tick = 0;
	};

	struct ComputePipelineCacheKey {
		SHA256Digest library_key;
		bool uses_argument_buffers = false;
		uint32_t argument_buffer_count = 0;
		uint64_t dynamic_buffer_mask = 0;
		LocalVector<PipelineSpecConstKey> spec_constants;
		uint32_t cached_hash = 0;

		uint32_t hash() const { return cached_hash; }
		bool operator==(const ComputePipelineCacheKey &p_rhs) const;
	};

	static bool _unspecialized_compute_key(const Ref<RenderingShaderContainerMetal> &p_container, const SHA256Digest &p_library_key, ComputePipelineCacheKey &r_key);

	struct ComputePipelineHeaderKey {
		SHA256Digest source_hash;
		uint32_t compressed_hash_lo = 0;
		uint32_t compressed_hash_hi = 0;
		uint32_t compressed_size = 0;
		uint32_t decompressed_size = 0;
		uint32_t compression_flags = 0;
		uint32_t source_size = 0;
		uint32_t library_size = 0;
		uint32_t requested_flags = 0;
		uint32_t msl_version = 0;
		uint32_t compiled_platform = 0;
		uint32_t compiled_gpu_family = 0;
		uint32_t profile_min_os_version = 0;
		uint32_t binary_os_min_version = 0;
		uint32_t packed_bits = 0;
		uint32_t argument_buffer_count = 0;
		uint64_t dynamic_buffer_mask = 0;
		uint32_t cached_hash = 0;

		bool operator==(const ComputePipelineHeaderKey &p_rhs) const {
			return cached_hash == p_rhs.cached_hash &&
					compressed_hash_lo == p_rhs.compressed_hash_lo &&
					compressed_hash_hi == p_rhs.compressed_hash_hi &&
					compressed_size == p_rhs.compressed_size &&
					decompressed_size == p_rhs.decompressed_size &&
					compression_flags == p_rhs.compression_flags &&
					source_size == p_rhs.source_size &&
					library_size == p_rhs.library_size &&
					requested_flags == p_rhs.requested_flags &&
					msl_version == p_rhs.msl_version &&
					compiled_platform == p_rhs.compiled_platform &&
					compiled_gpu_family == p_rhs.compiled_gpu_family &&
					profile_min_os_version == p_rhs.profile_min_os_version &&
					binary_os_min_version == p_rhs.binary_os_min_version &&
					packed_bits == p_rhs.packed_bits &&
					argument_buffer_count == p_rhs.argument_buffer_count &&
					dynamic_buffer_mask == p_rhs.dynamic_buffer_mask &&
					memcmp(source_hash.data, p_rhs.source_hash.data, sizeof(source_hash.data)) == 0;
		}
	};

	struct ComputePipelineHeaderKeyHasher {
		static _FORCE_INLINE_ uint32_t hash(const ComputePipelineHeaderKey &p_key) {
			return p_key.cached_hash;
		}
	};

	static bool _unspecialized_compute_header_key(const Ref<RenderingShaderContainerMetal> &p_container,
			const RenderingShaderContainer::Shader &p_shader,
			const RenderingShaderContainerMetal::StageData &p_stage_data,
			bool p_effective_disable,
			ComputePipelineHeaderKey &r_key);

	struct ComputePipelineCacheKeyHasher {
		static _FORCE_INLINE_ uint32_t hash(const ComputePipelineCacheKey &p_key) {
			return p_key.cached_hash;
		}
	};

	struct ComputePipelineCacheEntry {
		NS::SharedPtr<MTL::ComputePipelineState> state;
		uint64_t last_used_tick = 0;
	};

	static constexpr uint32_t MAX_RENDER_PSO_CACHE_ENTRIES = 512;
	static constexpr uint32_t MAX_RENDER_PSO_CACHE_ENTRIES_4GB_IOS = 256;
	static constexpr uint32_t MAX_COMPUTE_PSO_CACHE_ENTRIES = 2048;
	static constexpr uint32_t MAX_COMPUTE_PSO_CACHE_ENTRIES_IOS = 1024;
	static constexpr uint32_t MAX_COMPUTE_PSO_CACHE_ENTRIES_4GB_IOS = 512;
	static constexpr uint32_t MAX_FAILED_PSO_CACHE_ENTRIES = 512;
	mutable Mutex pipeline_state_cache_mutex;
	uint64_t render_pso_cache_lru_clock = 0;
	uint64_t compute_pso_cache_lru_clock = 0;
	HashMap<RenderPipelineCacheKey, RenderPipelineCacheEntry, RenderPipelineCacheKeyHasher> render_pso_cache;
	HashMap<ComputePipelineCacheKey, ComputePipelineCacheEntry, ComputePipelineCacheKeyHasher> compute_pso_cache;
	HashMap<ComputePipelineHeaderKey, ComputePipelineCacheKey, ComputePipelineHeaderKeyHasher> compute_pso_header_index;
	HashSet<RenderPipelineCacheKey, RenderPipelineCacheKeyHasher> failed_render_pso_keys;
	HashSet<ComputePipelineCacheKey, ComputePipelineCacheKeyHasher> failed_compute_pso_keys;
	HashMap<SHA256Digest, LocalVector<ComputePipelineCacheKey>> compute_pso_keys_by_library;
	HashMap<SHA256Digest, LocalVector<ComputePipelineCacheKey>> failed_compute_pso_keys_by_library;
	HashMap<SHA256Digest, uint32_t> compute_shader_owners_by_library;
	HashSet<ComputePipelineCacheKey, ComputePipelineCacheKeyHasher> compute_archive_known_keys;
	void evict_compute_pso_for_library(const SHA256Digest &p_library_key);
	void _record_failed_render_pso(const RenderPipelineCacheKey &p_key);
	void _record_failed_compute_pso(const ComputePipelineCacheKey &p_key);
	void _erase_failed_compute_pso_locked(const ComputePipelineCacheKey &p_key);
	std::atomic<uint64_t> render_pso_cache_hits{ 0 };
	std::atomic<uint64_t> render_pso_cache_misses{ 0 };
	std::atomic<uint64_t> compute_pso_cache_hits{ 0 };
	std::atomic<uint64_t> compute_pso_cache_misses{ 0 };
	std::atomic<uint64_t> failed_render_pso_cache_hits{ 0 };
	std::atomic<uint64_t> failed_compute_pso_cache_hits{ 0 };
	static std::atomic<uint64_t> total_render_pso_cache_hits;
	static std::atomic<uint64_t> total_render_pso_cache_misses;
	static std::atomic<uint64_t> total_compute_pso_cache_hits;
	static std::atomic<uint64_t> total_compute_pso_cache_misses;
	static std::atomic<uint64_t> total_compute_pso_cache_evictions;
	static std::atomic<uint64_t> total_compute_libraries_released;
	static std::atomic<uint64_t> total_render_libraries_released;
	static std::atomic<uint64_t> total_lazy_libraries_unloaded;
	static std::atomic<uint64_t> total_compute_archive_hits;
	static std::atomic<uint64_t> total_compute_archive_misses;
	static std::atomic<uint64_t> total_compute_archive_additions;
	static std::atomic<uint64_t> total_render_archive_hits;
	static std::atomic<uint64_t> total_render_archive_misses;
	std::atomic<uint64_t> render_archive_loaded_disk_bytes{ 0 };
	std::atomic<uint64_t> compute_archive_loaded_disk_bytes{ 0 };

	struct WarmLazyLibraryEntry {
		std::weak_ptr<MDLibrary> library;
	};
	struct WarmLazyLibraryEvict {
		std::shared_ptr<MDLibrary> library;
		bool is_render = false;
		bool is_prewarm = false;
	};
	std::atomic<uint32_t> last_segment_frame{ 0 };
	bool local_driver_registered = false;
	Mutex warm_lazy_libraries_mutex;
	LocalVector<WarmLazyLibraryEntry> warm_lazy_libraries;
	LocalVector<WarmLazyLibraryEntry> warm_render_lazy_libraries;
	void _track_warm_lazy_library(const std::shared_ptr<MDLibrary> &p_lib, bool p_is_render);
	bool _sweep_warm_lazy_libraries(uint32_t p_frames_drawn, bool p_force_all = false);
	void _register_local_driver();
	void _unregister_local_driver();
	void _tick_local_idle_maintenance();

	bool _enable_debug_labels = false;

	struct MDArgBufferArena {
		static constexpr uint32_t DEFAULT_CHUNK_SIZE = 4u * 1024u * 1024u;
		static constexpr uint32_t IOS_CHUNK_SIZE = 1u * 1024u * 1024u;
		static constexpr uint32_t IOS_4GB_CHUNK_SIZE = 512u * 1024u;
		static constexpr uint32_t BUCKET_COUNT = 8;
		static constexpr uint32_t BUCKET_SIZES[BUCKET_COUNT] = { 64, 128, 192, 256, 384, 512, 768, 1024 };

		struct Chunk {
			MetalBuffer buffer;
			uint32_t head = 0;
			uint32_t capacity = 0;
			uint32_t live_count = 0;
			uint64_t empty_epoch = 0;
			uint64_t empty_serial = 0;
		};
		struct FreeSlot {
			uint16_t chunk_index = 0;
			uint32_t offset = 0;
		};

		Mutex mutex;
		uint32_t min_align = 64;
		uint32_t chunk_size = DEFAULT_CHUNK_SIZE;
		uint64_t idle_epoch = 0;
		LocalVector<Chunk> chunks;
		LocalVector<FreeSlot> free_lists[BUCKET_COUNT];

		bool allocate(uint32_t p_size, MetalAllocator *p_allocator, MTL::ResourceOptions p_base_hazard_tracking, bool p_debug_labels, MTL::Buffer *&r_buffer, uint32_t &r_offset, uint16_t &r_bucket, uint16_t &r_chunk);
		void release(uint16_t p_bucket, uint16_t p_chunk, uint32_t p_offset, uint64_t p_current_serial);
		void trim_idle(MetalAllocator *p_allocator, uint64_t p_min_idle_epochs, uint64_t p_min_inflight_serial, uint64_t p_snapshot_next_serial, bool p_all_gpu_idle);
		void clear(MetalAllocator *p_allocator);
	} _arg_buffer_arena;
	void _trim_arg_buffer_arena_idle();

#pragma mark - Copy Queue

	Mutex copy_queue_mutex;
	/// A command queue used for internal copy operations.
	NS::SharedPtr<MTL::CommandQueue> copy_queue;
	// If this is not nullptr, there are pending copy operations.
	NS::SharedPtr<MTL::CommandBuffer> copy_queue_command_buffer;
	NS::SharedPtr<MTL::BlitCommandEncoder> copy_queue_blit_encoder;
	CompletionRecord *copy_queue_completion_record = nullptr;
	MetalBuffer copy_queue_buffer;
	NS::UInteger copy_queue_buffer_offset = 0;

	_FORCE_INLINE_ NS::UInteger _copy_queue_buffer_available() const {
		return copy_queue_buffer.buffer.get()->length() - copy_queue_buffer_offset;
	}

	/// Marks p_size bytes as consumed from the copy queue buffer, aligning the new offset to 16 bytes.
	_FORCE_INLINE_ void _copy_queue_buffer_consume(NS::UInteger p_size) {
		// Round up the end of the consumed region so the next copy starts aligned and the offset
		// never exceeds the buffer length (which would underflow _copy_queue_buffer_available()).
		copy_queue_buffer_offset = round_up_to_alignment(copy_queue_buffer_offset + p_size, 16);
	}

	/// Returns a pointer to the current position in the copy queue buffer.
	_FORCE_INLINE_ void *_copy_queue_buffer_ptr() const {
		return static_cast<uint8_t *>(copy_queue_buffer.buffer.get()->contents()) + copy_queue_buffer_offset;
	}

	_FORCE_INLINE_ MTL::CommandBuffer *_copy_queue_command_buffer() {
		if (!copy_queue_command_buffer) {
			DEV_ASSERT(!copy_queue_blit_encoder);
			copy_queue_command_buffer = NS::RetainPtr(copy_queue.get()->commandBufferWithUnretainedReferences());
		}
		return copy_queue_command_buffer.get();
	}

	_FORCE_INLINE_ MTL::BlitCommandEncoder *_copy_queue_blit_encoder() {
		if (!copy_queue_blit_encoder) {
			MTL::BlitCommandEncoder *enc = _copy_queue_command_buffer()->blitCommandEncoder();
			copy_queue_blit_encoder = NS::RetainPtr(enc);
		}
		return copy_queue_blit_encoder.get();
	}

	Error _copy_queue_copy_to_buffer(Span<uint8_t> p_src_data, MTL::Buffer *p_dst_buffer, uint64_t p_dst_offset = 0);
	Error _copy_queue_flush(bool p_nonblocking = false);
	Error _copy_queue_initialize();

	NS::SharedPtr<MTL::CaptureScope> device_scope;

	String pipeline_cache_id;

	virtual MTL::CommandQueue *get_command_queue() const = 0;
	GODOT_CLANG_WARNING_PUSH_AND_IGNORE("-Wunguarded-availability")
	virtual void add_residency_set_to_main_queue(MTL::ResidencySet *p_set) = 0;
	virtual void remove_residency_set_to_main_queue(MTL::ResidencySet *p_set) = 0;
	NS::SharedPtr<MTL::ResidencySet> main_residency_set;
	Mutex main_residency_mutex;
	LocalVector<MTL::Heap *> synced_residency_heaps;
	std::atomic<uint64_t> synced_residency_heap_gen{ 0 };
	bool _sync_main_residency_set_slow();
	void _release_main_residency_set();
	GODOT_CLANG_WARNING_POP

	SyncMode sync_mode = Barriers;
	MTL::ResourceOptions base_hazard_tracking = MTL::ResourceHazardTrackingModeTracked;

	/// Textures imported via texture_create_from_extension. They are not heap-backed,
	/// so barriers mode must make them resident explicitly at encoder creation time.
	Mutex imported_textures_mutex;
	LocalVector<MTL::Texture *> imported_textures;
	std::atomic<uint32_t> imported_textures_count{ 0u };
	Error last_uniform_set_create_error = OK;

public:
	Error take_last_uniform_set_create_error() override {
		Error err = last_uniform_set_create_error;
		last_uniform_set_create_error = OK;
		return err;
	}
	void trim_memory_pressure() override;
	Error qualification_prepare_segment(QueueCallReport &r_report, bool p_nonblocking = true) override;
	bool native_call_observation_supported() const override { return true; }
	FencePollResult native_call_poll(uint64_t p_native_serial) override;
	FencePollResult native_call_wait(uint64_t p_native_serial) override;
	Error native_call_recycle(uint64_t p_native_serial) override;
	Error native_call_recycle_wait(uint64_t p_native_serial) override;
	Error native_call_retain(uint64_t p_native_serial) override;
	Error native_call_release(uint64_t p_native_serial) override;
	void encode_imported_resources(MTL::RenderCommandEncoder *p_enc);
	void encode_imported_resources(MTL::ComputeCommandEncoder *p_enc);
	_FORCE_INLINE_ bool sync_main_residency_set() {
		if (!main_residency_set) {
			return false;
		}
		if (likely(allocator != nullptr && allocator->get_heap_generation() == synced_residency_heap_gen.load(std::memory_order_acquire))) {
			return true;
		}
		return _sync_main_residency_set_slow();
	}
	MTL::ComputePipelineState *get_scatter_copy_pipeline();
	MTL::ComputePipelineState *get_scatter_clear_small_pipeline();
	MTL::ComputePipelineState *get_scatter_clear_bulk_pipeline();
	MTL::ComputePipelineState *get_status_gather_reduce_pipeline();
	MTL::ComputePipelineState *get_status_gather_reduce_batch_pipeline();
	MTL::ComputePipelineState *get_particles_external_guard_fused_batch_pipeline();

private:
	void _ensure_scatter_transfer_pipelines_initialized();
	void _ensure_status_gather_reduce_pipelines_initialized();
	void _ensure_particles_external_guard_fused_batch_pipeline_initialized();
	Mutex scatter_transfer_pipelines_mutex;
	NS::SharedPtr<MTL::ComputePipelineState> scatter_copy_pipeline;
	NS::SharedPtr<MTL::ComputePipelineState> scatter_clear_small_pipeline;
	NS::SharedPtr<MTL::ComputePipelineState> scatter_clear_bulk_pipeline;
	std::atomic<MTL::ComputePipelineState *> scatter_copy_pipeline_raw{ nullptr };
	std::atomic<MTL::ComputePipelineState *> scatter_clear_small_pipeline_raw{ nullptr };
	std::atomic<MTL::ComputePipelineState *> scatter_clear_bulk_pipeline_raw{ nullptr };
	std::atomic<bool> scatter_transfer_pipelines_attempted{ false };
	Mutex status_gather_reduce_pipeline_mutex;
	NS::SharedPtr<MTL::ComputePipelineState> status_gather_reduce_pipeline;
	NS::SharedPtr<MTL::ComputePipelineState> status_gather_reduce_batch_pipeline;
	std::atomic<MTL::ComputePipelineState *> status_gather_reduce_pipeline_raw{ nullptr };
	std::atomic<MTL::ComputePipelineState *> status_gather_reduce_batch_pipeline_raw{ nullptr };
	std::atomic<bool> status_gather_reduce_pipeline_attempted{ false };
	Mutex particles_external_guard_fused_batch_pipeline_mutex;
	NS::SharedPtr<MTL::ComputePipelineState> particles_external_guard_fused_batch_pipeline;
	std::atomic<MTL::ComputePipelineState *> particles_external_guard_fused_batch_pipeline_raw{ nullptr };
	std::atomic<bool> particles_external_guard_fused_batch_pipeline_attempted{ false };

protected:
	virtual Error _create_device();
	/// Resolves the final sync_mode for this driver (may downgrade/upgrade
	/// based on OS support). Called from _initialize() before the allocator
	/// is created, so use_heaps sees the final value.
	virtual void _resolve_sync_mode() {}
	void _check_capabilities();
	Error _initialize(uint32_t p_device_index, uint32_t p_frame_count);

#pragma mark - Shader Cache

	ShaderLoadStrategy _shader_load_strategy = ShaderLoadStrategy::DEFAULT;

	/**
	 * The shader cache is a map of hashes of the Metal source to shader cache entries.
	 *
	 * To prevent unbounded growth of the cache, cache entries are automatically freed when
	 * there are no more references to the MDLibrary associated with the cache entry.
	 */
	static constexpr uint32_t MAX_PREWARMED_COMPUTE_LIBRARIES = 1024u;
	static constexpr uint32_t MAX_PREWARMED_COMPUTE_LIBRARIES_IOS = 128u;
	static constexpr uint32_t MAX_PREWARMED_COMPUTE_LIBRARIES_4GB_IOS = 24u;
#if defined(IOS_ENABLED)
	static constexpr uint32_t PREWARMED_COMPUTE_IDLE_FRAMES = 600u;
	static constexpr uint32_t PREWARMED_COMPUTE_IDLE_FRAMES_4GB_IOS = 300u;
#else
	static constexpr uint32_t PREWARMED_COMPUTE_IDLE_FRAMES = 60u;
	static constexpr uint32_t PREWARMED_COMPUTE_IDLE_FRAMES_4GB_IOS = 4u;
#endif
	static constexpr uint32_t MAX_PREWARM_EVICTS_PER_FRAME = 4u;
	static constexpr uint32_t MAX_PREWARM_EVICTS_PER_FRAME_4GB_IOS = 32u;
	bool tight_4gb_ios = false;
	_FORCE_INLINE_ uint32_t _max_prewarmed_compute_libraries() const {
		if (tight_4gb_ios) {
			return MAX_PREWARMED_COMPUTE_LIBRARIES_4GB_IOS;
		}
#if defined(IOS_ENABLED)
		return MAX_PREWARMED_COMPUTE_LIBRARIES_IOS;
#else
		return MAX_PREWARMED_COMPUTE_LIBRARIES;
#endif
	}
	_FORCE_INLINE_ uint32_t _prewarmed_compute_idle_frames() const {
		return tight_4gb_ios ? PREWARMED_COMPUTE_IDLE_FRAMES_4GB_IOS : PREWARMED_COMPUTE_IDLE_FRAMES;
	}
	_FORCE_INLINE_ uint32_t _max_prewarm_evicts_per_frame() const {
		return tight_4gb_ios ? MAX_PREWARM_EVICTS_PER_FRAME_4GB_IOS : MAX_PREWARM_EVICTS_PER_FRAME;
	}
	_FORCE_INLINE_ uint32_t _max_render_pso_cache_entries() const {
		return tight_4gb_ios ? MAX_RENDER_PSO_CACHE_ENTRIES_4GB_IOS : MAX_RENDER_PSO_CACHE_ENTRIES;
	}
	_FORCE_INLINE_ uint32_t _max_compute_pso_cache_entries() const {
		if (tight_4gb_ios) {
			return MAX_COMPUTE_PSO_CACHE_ENTRIES_4GB_IOS;
		}
#if defined(IOS_ENABLED)
		return MAX_COMPUTE_PSO_CACHE_ENTRIES_IOS;
#else
		return MAX_COMPUTE_PSO_CACHE_ENTRIES;
#endif
	}
	_FORCE_INLINE_ uint32_t _max_warm_lazy_libraries() const {
		return tight_4gb_ios ? MAX_WARM_LAZY_LIBRARIES_4GB_IOS : MAX_WARM_LAZY_LIBRARIES;
	}
	_FORCE_INLINE_ uint32_t _max_warm_render_lazy_libraries(bool p_hold_for_archive) const {
		if (tight_4gb_ios) {
			return MAX_WARM_RENDER_LAZY_LIBRARIES_4GB_IOS;
		}
		return p_hold_for_archive ? MAX_WARM_RENDER_LAZY_LIBRARIES_ARCHIVE_HOLD : MAX_WARM_RENDER_LAZY_LIBRARIES;
	}
	HashMap<SHA256Digest, ShaderCacheEntry *> _shader_cache;
	HashMap<SHA256Digest, std::shared_ptr<MDLibrary>> _prewarmed_libraries;
	LocalVector<SHA256Digest> _prewarmed_order;
	dispatch_group_t _async_prewarm_group = nullptr;
	Mutex _shader_cache_lock;
	void shader_cache_free_entry(ShaderCacheEntry *p_entry);
	std::optional<std::shared_ptr<MDLibrary>> shader_cache_get_library(const SHA256Digest &key);
	void shader_cache_set_entry(const SHA256Digest &key, ShaderCacheEntry *p_entry);
	void _erase_prewarmed_library(const SHA256Digest &p_key);

public:
	virtual Error initialize(uint32_t p_device_index, uint32_t p_frame_count) override = 0;

#pragma mark - Memory

#pragma mark - Buffers

public:
	struct BufferInfo : MetalBuffer {
		// Descriptor-visible bytes, excluding allocator padding and all other
		// persistent frames. Dynamic size_bytes is a stride, not this extent.
		uint64_t logical_size = 0;
		uint64_t gpu_address = 0;
		_FORCE_INLINE_ bool is_dynamic() const { return _frame_idx != UINT32_MAX; }
		_FORCE_INLINE_ uint32_t frame_index() const { return _frame_idx; }
		_FORCE_INLINE_ void set_frame_index(uint32_t p_frame_index) { _frame_idx = p_frame_index; }

	protected:
		// If dynamic buffer, then its range is [0; RenderingDeviceDriverMetal::frame_count)
		// else it's UINT32_MAX.
		uint32_t _frame_idx = UINT32_MAX;
	};

	virtual BufferID buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) override final;
	virtual bool buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) override final;
	virtual void buffer_free(BufferID p_buffer) override final;
	virtual uint64_t buffer_get_allocation_size(BufferID p_buffer) override final;
	virtual uint8_t *buffer_map(BufferID p_buffer) override final;
	virtual void buffer_unmap(BufferID p_buffer) override final;
	virtual uint8_t *buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) override final;
	virtual uint64_t buffer_get_dynamic_offsets(Span<BufferID> p_buffers) override final;
	virtual uint64_t buffer_get_device_address(BufferID p_buffer) override final;

#pragma mark - Texture

private:
	// Returns true if the texture is a valid linear format.
	bool is_valid_linear(const TextureFormat &p_format) const;
	NS::SharedPtr<MTL::TextureDescriptor> _depth_allocation_descriptor(uint32_t p_width, uint32_t p_height) const;

public:
	struct TextureInfo : MetalTexture {
		// Backing buffer for linear (buffer-backed) textures; empty otherwise.
		MetalBuffer linear_backing;
		// True if `texture` stores an MTLRasterizationRateMap in place of a texture.
		// If this flag is set, cast `texture` to MTL::RasterizationRateMap before use.
		bool rasterization_rate_map = false;
		// True for texture_create_from_extension imports (needs explicit
		// residency in Metal 3 barriers mode; see encode_imported_resources).
		bool imported = false;
		// True for textures placed inside an explicit transient aliasing MTL::Heap.
		bool is_aliased = false;
	};

	struct AliasingPoolInfo {
		MTL::Heap *heap = nullptr;
		uint64_t size = 0;
	};

	NS::SharedPtr<MTL::TextureDescriptor> _build_aliased_texture_descriptor(const TextureFormat &p_format, const TextureView &p_view) const;

	Error depth_allocation_quote(uint32_t p_width, uint32_t p_height, DepthAllocationQuote &r_quote) override final;
	virtual TextureID texture_create(const TextureFormat &p_format, const TextureView &p_view) override final;
	virtual bool texture_get_aliasing_requirements(const TextureFormat &p_format, uint64_t &r_size, uint64_t &r_alignment, uint32_t &r_memory_type_bits) override final;
	virtual AliasingPoolID aliasing_pool_create(uint64_t p_size, uint32_t p_memory_type_bits) override final;
	virtual void aliasing_pool_free(AliasingPoolID p_pool) override final;
	virtual uint64_t aliasing_pool_get_size(AliasingPoolID p_pool) override final;
	virtual TextureID texture_create_aliased(const TextureFormat &p_format, const TextureView &p_view, AliasingPoolID p_pool, uint64_t p_offset) override final;
	virtual TextureSamples texture_get_nearest_supported_samples(const TextureFormat &p_format) override final;
	virtual TextureID texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) override final;
	virtual TextureID texture_create_shared(TextureID p_original_texture, const TextureView &p_view) override final;
	virtual TextureID texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) override final;
	virtual void texture_free(TextureID p_texture) override final;
	virtual uint64_t texture_get_allocation_size(TextureID p_texture) override final;
	virtual void texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) override final;
	virtual Vector<uint8_t> texture_get_data(TextureID p_texture, uint32_t p_layer) override final;
	virtual BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) override final;
	virtual bool texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) override final;

#pragma mark - Sampler

public:
	virtual SamplerID sampler_create(const SamplerState &p_state) final override;
	virtual void sampler_free(SamplerID p_sampler) final override;
	virtual bool sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) override final;

#pragma mark - Vertex Array

private:
public:
	virtual VertexFormatID vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) override final;
	virtual void vertex_format_free(VertexFormatID p_vertex_format) override final;

#pragma mark - Barriers

public:
	virtual void command_pipeline_barrier(
			CommandBufferID p_cmd_buffer,
			BitField<PipelineStageBits> p_src_stages,
			BitField<PipelineStageBits> p_dst_stages,
			VectorView<MemoryAccessBarrier> p_memory_barriers,
			VectorView<BufferBarrier> p_buffer_barriers,
			VectorView<TextureBarrier> p_texture_barriers,
			VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) override final;

#pragma mark - Fences

public:
	virtual FenceID fence_create() override = 0;
	virtual Error fence_wait(FenceID p_fence) override = 0;
	virtual void fence_free(FenceID p_fence) override = 0;

#pragma mark - Semaphores

public:
	virtual SemaphoreID semaphore_create() override = 0;
	virtual void semaphore_free(SemaphoreID p_semaphore) override = 0;

#pragma mark - Commands
	// ----- QUEUE FAMILY -----

	virtual CommandQueueFamilyID command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface = 0) override final;

	// ----- QUEUE -----

public:
	virtual CommandQueueID command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue = false) override = 0;
	virtual Error command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) override = 0;
	virtual void command_queue_free(CommandQueueID p_cmd_queue) override = 0;

	// ----- POOL -----

	virtual CommandPoolID command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) override = 0;
	virtual bool command_pool_reset(CommandPoolID p_cmd_pool) override = 0;
	virtual void command_pool_free(CommandPoolID p_cmd_pool) override = 0;

	// ----- BUFFER -----

public:
	virtual CommandBufferID command_buffer_create(CommandPoolID p_cmd_pool) override = 0;
	virtual bool command_buffer_begin(CommandBufferID p_cmd_buffer) override final;
	virtual bool command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) override final;
	virtual void command_buffer_end(CommandBufferID p_cmd_buffer) override final;
	virtual void command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) override final;

#pragma mark - Swapchain

protected:
	struct SwapChain {
		RenderingContextDriver::SurfaceID surface = RenderingContextDriver::SurfaceID();
		RenderPassID render_pass;
		DataFormat data_format = DATA_FORMAT_MAX;
		ColorSpace color_space = COLOR_SPACE_MAX;
	};

	RenderPassID _swap_chain_create_render_pass(DataFormat p_format);
	void _swap_chain_release(SwapChain *p_swap_chain);
	void _swap_chain_release_buffers(SwapChain *p_swap_chain);

public:
	virtual SwapChainID swap_chain_create(RenderingContextDriver::SurfaceID p_surface) override final;
	virtual Error swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) override final;
	virtual FramebufferID swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) override final;
	virtual RenderPassID swap_chain_get_render_pass(SwapChainID p_swap_chain) override final;
	virtual DataFormat swap_chain_get_format(SwapChainID p_swap_chain) override final;
	virtual ColorSpace swap_chain_get_color_space(SwapChainID p_swap_chain) override final;
	virtual bool swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) override final;
	virtual void swap_chain_set_max_fps(SwapChainID p_swap_chain, int p_max_fps) override final;
	virtual void swap_chain_free(SwapChainID p_swap_chain) override final;

#pragma mark - Frame Buffer

	virtual FramebufferID framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) override final;
	virtual void framebuffer_free(FramebufferID p_framebuffer) override final;

#pragma mark - Shader

private:
	// Serialization types need access to private state.

	friend struct ShaderStageData;
	friend struct SpecializationConstantData;
	friend struct UniformData;
	friend struct ShaderBinaryData;
	friend struct PushConstantData;

public:
	virtual ShaderID shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) override final;
	virtual Error shader_prewarm_container_async(const Ref<RenderingShaderContainer> &p_shader_container, bool p_wait_ready = false) override final;
	virtual bool shader_prewarm_libraries_async(ShaderID p_shader) override final;
	bool shader_retire_ready_nonblocking(ShaderID p_shader) const override;
	virtual void shader_free(ShaderID p_shader) override final;
	virtual void shader_destroy_modules(ShaderID p_shader) override final;
	virtual const RenderingShaderContainerFormat &get_shader_container_format() const override final;

#pragma mark - Uniform Set

public:
	virtual UniformSetID uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) override final;
	virtual void uniform_set_free(UniformSetID p_uniform_set) override final;
	virtual uint32_t uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const override final;

#pragma mark - Commands

	virtual void command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override final;

#pragma mark Transfer

public:
	virtual void command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) override final;
	virtual void command_clear_buffer_batch(CommandBufferID p_cmd_buffer, VectorView<BufferBatchClear> p_clears) override final;
	virtual void command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) override final;
	virtual void command_copy_buffer_batch(CommandBufferID p_cmd_buffer, VectorView<BufferBatchCopy> p_copies) override final;
	virtual bool supports_compute_batch_transfers() const override final;
	virtual bool supports_compute_transfer_any_buffer() const override final { return supports_compute_batch_transfers(); }
	virtual bool command_wave_status_gather(
			CommandBufferID p_cmd_buffer,
			BufferID p_dst_status_buffer,
			uint64_t p_dst_slot_byte_offset,
			uint64_t p_wave_exec_seq,
			uint32_t p_fault_count,
			uint32_t p_gate_count,
			uint32_t p_count_count,
			VectorView<WaveStatusGatherDesc> p_gathers,
			WaveCompletionCallback p_completion_callback,
			void *p_completion_userdata) override final;
	virtual bool command_wave_status_gather_batch(
			CommandBufferID p_cmd_buffer,
			VectorView<WaveStatusGatherBatchItem> p_items,
			VectorView<WaveStatusGatherDesc> p_all_gathers) override final;
	virtual bool supports_particles_external_guard_fused_batch() const override final;
	virtual void command_particles_external_guard_fused_batch(CommandBufferID p_cmd_buffer, VectorView<ParticlesExternalGuardFusedDesc> p_descs, bool p_any_host_visible_dst) override final;

	virtual void command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) override final;
	virtual void command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) override final;
	virtual void command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) override final;
	virtual void command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) override final;

	virtual void command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) override final;
	virtual void command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) override final;

#pragma mark Pipeline

private:
	Result<NS::SharedPtr<MTL::Function>> _create_function(MDLibrary *p_library, NS::String *p_name, VectorView<PipelineSpecializationConstant> &p_specialization_constants);
	std::shared_ptr<MDLibrary> _get_or_create_remapped_frag_library(MDRenderShader *p_shader, const uint32_t *p_out_slots, uint32_t p_out_count, const uint32_t *p_in_slots, uint32_t p_in_count);

public:
	virtual void pipeline_free(PipelineID p_pipeline_id) override final;

	// ----- BINDING -----

	virtual void command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) override final;

	// ----- CACHE -----
private:
	String _pipeline_cache_fingerprint() const;
	String _pipeline_get_cache_path() const;
	bool _is_archive_cap_enforced() const {
		return !archive_fail_on_miss;
	}
	String _pipeline_get_compute_cache_path() const;
#if TARGET_OS_OSX
	static constexpr uint32_t RENDER_AIR_CACHE_MIN_SOURCE_BYTES = 0u;
	static constexpr uint64_t RENDER_AIR_CACHE_MAX_DIR_BYTES = 128ull * 1024ull * 1024ull;
	bool render_air_cache_enabled = false;
	dispatch_group_t _air_compile_group = nullptr;
	Mutex air_compile_mutex;
	HashSet<String> air_compile_dispatched;
	String _pipeline_get_air_cache_dir() const;
	void _maybe_enqueue_render_air_cache_compile(const std::shared_ptr<MDLibrary> &p_library);
#endif
#if defined(IOS_ENABLED)
	// Serializes cold render/compute PSO misses on iOS (after fast binary-archive probe misses)
	// so concurrent WorkerThreadPool/Main-thread compilations never overwhelm MTLCompilerService.
	Mutex ios_pso_compile_mutex;
#endif
	String _make_archive_temp_path(const String &p_cache_path) const;
	void _rotate_cache_generation_file(const String &p_cache_path, uint64_t p_cap_bytes);
	void _rebuild_fresh_render_archive_after_rotation(MTL::BinaryArchive *p_overflowed);
	void _rebuild_fresh_compute_archive_after_rotation(MTL::BinaryArchive *p_overflowed);
	void _reset_poisoned_render_archive(MTL::BinaryArchive *p_poisoned);
	void _reset_poisoned_compute_archive(MTL::BinaryArchive *p_poisoned);
	NS::SharedPtr<MTL::BinaryArchive> _load_archive_layer(const String &p_user_path, const String &p_aot_dir, bool p_use_user_cache, uint64_t p_max_bytes, uint64_t *r_loaded_bytes = nullptr);
	NS::SharedPtr<MTL::BinaryArchive> _acquire_pipeline_archive();
	NS::SharedPtr<MTL::BinaryArchive> _ensure_compute_archive(bool p_enable_disk);
	void _log_pipeline_cache_summary_once(const char *p_phase);
	bool _can_add_to_pipeline_archive(MTL::BinaryArchive *p_archive, bool p_is_compute, uint64_t p_pipeline_key_hash = 0, bool p_check_unarchivable = false);
	void _record_pipeline_archive_addition(MTL::BinaryArchive *p_archive, bool p_is_compute, uint64_t p_pipeline_key_hash = 0, NS::SharedPtr<MTL::RenderPipelineDescriptor> p_desc = nullptr, const CharString &p_shader_name = CharString());
	void _clear_recorded_render_archive_entries_for(MTL::BinaryArchive *p_owner);
	bool _try_self_heal_render_archive(MTL::BinaryArchive *p_archive, const String &p_cache_path, const String &p_tmp_path, const String &p_initial_error, bool p_enforce_cap, String *r_diag_reason = nullptr);
	void _serialize_archive_to_path(MTL::BinaryArchive *p_archive, const String &p_cache_path, uint32_t p_archive_count);
	bool _compute_archive_has_active_compiles() const;
	bool _claim_idle_compute_archive_flush(MTL::BinaryArchive *p_archive, uint64_t p_idle_epoch);
	void _serialize_compute_archive_to_path(MTL::BinaryArchive *p_archive, const String &p_cache_path, uint64_t p_idle_epoch = 0);
	void _wait_archive_release_task();
	void _wait_compute_archive_flush_task();
	void _dispatch_pipeline_archive_release(NS::SharedPtr<MTL::BinaryArchive> p_archive, bool p_serialize, uint32_t p_archive_count = 0, bool p_is_release = false);
	void _dispatch_compute_archive_release(NS::SharedPtr<MTL::BinaryArchive> p_archive, bool p_serialize);
	void _release_pipeline_archive_if_capped();
	void _release_compute_archive_if_capped();
	void _maybe_release_pipeline_archive(uint32_t p_frames_drawn);
	void _maybe_flush_compute_archive();
	static void _release_archive_task_func(void *p_userdata);
	static void _flush_compute_archive_task_func(void *p_userdata);
#if defined(IOS_ENABLED)
	friend struct AppleColdPsoReliefGuard;
	static constexpr uint32_t IOS_COLD_PSO_RELIEF_IDLE_FRAMES = 12u;
	static constexpr uint64_t IOS_ARCHIVE_RELEASE_RELIEF_RSS_BYTES = 550ull * 1024ull * 1024ull;
	static constexpr uint64_t IOS_ARCHIVE_RELEASE_RELIEF_RSS_BYTES_HIGH_MEM = 750ull * 1024ull * 1024ull;
	static constexpr uint64_t IOS_EMERGENCY_RELIEF_RSS_BYTES = 700ull * 1024ull * 1024ull;
	static constexpr uint64_t IOS_EMERGENCY_RELIEF_RSS_BYTES_HIGH_MEM = 950ull * 1024ull * 1024ull;
	std::atomic<bool> ios_compute_archive_relief_done{ false };
	std::atomic<bool> ios_render_archive_relief_done{ false };
	std::atomic<bool> ios_post_warmup_relief_done{ false };
	std::atomic<uint32_t> ios_cold_pso_burst_count{ 0u };
	std::atomic<uint32_t> ios_cold_pso_last_frame{ 0u };
	std::atomic<uint32_t> ios_last_relief_cold_count{ 0u };
	void _ios_record_cold_pso_compile();
	void _ios_maybe_relief_after_archive_release(bool p_is_compute);
	void _ios_maybe_relief_after_cold_pso_burst(uint32_t p_current_frame);
#endif

public:
	static String compute_pipeline_cache_fingerprint(const String &p_device_name, uint32_t p_api_major, uint32_t p_api_minor);
	static bool compute_archive_should_reopen(PipelineCacheMode p_mode, bool p_released_after_warmup, bool p_ram_released, uint32_t p_ram_released_frame, uint32_t p_current_frame, uint32_t p_cooldown_frames, bool p_enable_disk);
	static uint32_t select_archive_write_layer_index(const bool *p_layer_exists, const uint64_t *p_layer_mtimes, const bool *p_layer_is_shipped, uint32_t p_layer_count, bool &r_overflow);
	static bool rotate_cache_generation_file_non_destructive(const String &p_cache_path, uint64_t p_cap_bytes);
	virtual bool pipeline_cache_create(const Vector<uint8_t> &p_data) override final;
	virtual void pipeline_cache_free() override final;
	virtual size_t pipeline_cache_query_size() override final;
	virtual Vector<uint8_t> pipeline_cache_serialize() override final;
	virtual bool pipeline_cache_has_active_compiles() const override final;
	virtual bool pipeline_cache_release_ram() override final;
	virtual uint64_t shader_trim_cached_ir() override final;
	virtual void pipeline_cache_wait_pending_tasks() override final;

#pragma mark Rendering

	// ----- SUBPASS -----

	virtual RenderPassID render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) override final;
	virtual void render_pass_free(RenderPassID p_render_pass) override final;

	// ----- COMMANDS -----

public:
	virtual void command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) override final;
	virtual void command_end_render_pass(CommandBufferID p_cmd_buffer) override final;
	virtual void command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) override final;
	virtual void command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) override final;
	virtual void command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) override final;
	virtual void command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) override final;

	// Binding.
	virtual void command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override final;
	virtual void command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override final;

	// Drawing.
	virtual void command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) override final;
	virtual void command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) override final;
	virtual void command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override final;
	virtual void command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override final;

	// Buffer binding.
	virtual void command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) override final;
	virtual void command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) override final;

	// Dynamic state.
	virtual void command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) override final;
	virtual void command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) override final;

	// ----- PIPELINE -----

	virtual PipelineID render_pipeline_create(
			ShaderID p_shader,
			VertexFormatID p_vertex_format,
			RenderPrimitive p_render_primitive,
			PipelineRasterizationState p_rasterization_state,
			PipelineMultisampleState p_multisample_state,
			PipelineDepthStencilState p_depth_stencil_state,
			PipelineColorBlendState p_blend_state,
			VectorView<int32_t> p_color_attachments,
			BitField<PipelineDynamicStateFlags> p_dynamic_state,
			RenderPassID p_render_pass,
			uint32_t p_render_subpass,
			VectorView<PipelineSpecializationConstant> p_specialization_constants) override final;

#pragma mark - Compute

	// ----- COMMANDS -----

	virtual void command_begin_compute_pass(CommandBufferID p_cmd_buffer) override final;
	virtual void command_end_compute_pass(CommandBufferID p_cmd_buffer) override final;
	virtual void command_compute_memory_barrier(CommandBufferID p_cmd_buffer) override final;

	// Binding.
	virtual void command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override final;
	virtual void command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override final;

	// Dispatching.
	virtual void command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) override final;
	virtual void command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) override final;

	// ----- PIPELINE -----

	virtual PipelineID compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) override final;

#pragma mark - Raytracing

	// ----- ACCELERATION STRUCTURE -----

	virtual AccelerationStructureID blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) override final;
	bool blas_format_supported(DataFormat p_format) const override final;
	virtual AccelerationStructureID tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) override final;
	virtual void acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) override final;
	virtual void acceleration_structure_free(AccelerationStructureID p_acceleration_structure) override final;
	virtual uint32_t acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) override final;

	// ----- PIPELINE -----

	virtual RaytracingPipelineID raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) override final;
	virtual void raytracing_pipeline_free(RaytracingPipelineID p_pipeline) override final;

	virtual bool raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) override final;

	// ----- COMMANDS -----

	virtual void command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) override final;
	virtual void command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) override final;
	virtual void command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) override final;
	virtual void command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override final;
	virtual void command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) override final;

#pragma mark - Queries

	// ----- TIMESTAMP -----

	// Basic.
	virtual QueryPoolID timestamp_query_pool_create(uint32_t p_query_count) override;
	virtual void timestamp_query_pool_free(QueryPoolID p_pool_id) override;
	virtual void timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) override;
	virtual uint64_t timestamp_query_result_to_time(uint64_t p_result) override;

	// Commands.
	virtual void command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) override;
	virtual void command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) override;

#pragma mark - Labels

	virtual void command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) override final;
	virtual void command_end_label(CommandBufferID p_cmd_buffer) override final;
	virtual void command_group_end(CommandBufferID p_cmd_buffer) override final;

#pragma mark - Debug

	virtual void command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) override final;

#pragma mark - Submission

	virtual void begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) override final;
	virtual void end_segment() override final;
	virtual Error end_segment_checked(bool p_nonblocking = false) override final;

#pragma mark - Miscellaneous

	virtual void set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) override final;
	virtual uint64_t get_resource_native_handle(DriverResource p_type, ID p_driver_id) override final;
	virtual uint64_t get_total_memory_used() override final;
	virtual uint64_t get_lazily_memory_used() override final;
	virtual uint64_t limit_get(Limit p_limit) override final;
	virtual uint64_t api_trait_get(ApiTrait p_trait) override final;
	virtual bool has_feature(Features p_feature) override final;
	virtual const MultiviewCapabilities &get_multiview_capabilities() override final;
	virtual const FragmentShadingRateCapabilities &get_fragment_shading_rate_capabilities() override final;
	virtual const FragmentDensityMapCapabilities &get_fragment_density_map_capabilities() override final;
	virtual String get_api_version() const override final;
	virtual String get_pipeline_cache_uuid() const override final;
	virtual const Capabilities &get_capabilities() const override final;
	virtual bool is_composite_alpha_supported(CommandQueueID p_queue) const override final;

	// Metal-specific.
	MTL::Device *get_device() const { return device; }
	MetalAllocator *get_allocator() const { return allocator; }
	PixelFormats &get_pixel_formats() const { return *pixel_formats; }
	MDResourceCache &get_resource_cache() const { return *resource_cache; }
	const MetalDeviceProperties &get_device_properties() const { return *device_properties; }

	_FORCE_INLINE_ uint32_t get_metal_buffer_index_for_vertex_attribute_binding(uint32_t p_binding) {
		return (device_properties->limits.maxPerStageBufferCount - 1) - p_binding;
	}

	size_t get_texel_buffer_alignment_for_format(RDD::DataFormat p_format) const;
	size_t get_texel_buffer_alignment_for_format(MTL::PixelFormat p_format) const;

	_FORCE_INLINE_ uint32_t frame_count() const { return _frame_count; }
	_FORCE_INLINE_ uint32_t frame_index() const { return _frame_index; }
	_FORCE_INLINE_ uint32_t frames_drawn() const { return _frames_drawn; }

	uint64_t get_render_pso_cache_hits() const { return render_pso_cache_hits.load(std::memory_order_relaxed); }
	uint64_t get_render_pso_cache_misses() const { return render_pso_cache_misses.load(std::memory_order_relaxed); }
	uint64_t get_compute_pso_cache_hits() const { return compute_pso_cache_hits.load(std::memory_order_relaxed); }
	uint64_t get_compute_pso_cache_misses() const { return compute_pso_cache_misses.load(std::memory_order_relaxed); }
	static uint64_t get_total_render_pso_cache_hits() { return total_render_pso_cache_hits.load(std::memory_order_relaxed); }
	static uint64_t get_total_render_pso_cache_misses() { return total_render_pso_cache_misses.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_pso_cache_hits() { return total_compute_pso_cache_hits.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_pso_cache_misses() { return total_compute_pso_cache_misses.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_pso_cache_evictions() { return total_compute_pso_cache_evictions.load(std::memory_order_relaxed); }
#if defined(IOS_ENABLED)
	static constexpr uint32_t LAZY_LIB_IDLE_FRAMES = 300u;
	static constexpr uint32_t MAX_WARM_LAZY_LIBRARIES = 64u;
	static constexpr uint32_t MAX_WARM_LAZY_LIBRARIES_4GB_IOS = 16u;
	static constexpr uint32_t RENDER_LAZY_LIB_IDLE_FRAMES = 900u;
#else
	static constexpr uint32_t LAZY_LIB_IDLE_FRAMES = 4u;
	static constexpr uint32_t MAX_WARM_LAZY_LIBRARIES = 64u;
	static constexpr uint32_t MAX_WARM_LAZY_LIBRARIES_4GB_IOS = 16u;
	static constexpr uint32_t RENDER_LAZY_LIB_IDLE_FRAMES = 60u;
#endif
	static constexpr uint32_t MAX_WARM_RENDER_LAZY_LIBRARIES = 64u;
	static constexpr uint32_t MAX_WARM_RENDER_LAZY_LIBRARIES_ARCHIVE_HOLD = 128u;
	static constexpr uint32_t MAX_WARM_RENDER_LAZY_LIBRARIES_4GB_IOS = 32u;
	static constexpr uint32_t LAZY_LIB_MAX_EVICTS_PER_FRAME = 4u;
	static uint64_t get_total_compute_libraries_released() { return total_compute_libraries_released.load(std::memory_order_relaxed); }
	static uint64_t get_total_render_libraries_released() { return total_render_libraries_released.load(std::memory_order_relaxed); }
	static uint64_t get_total_lazy_libraries_unloaded() { return total_lazy_libraries_unloaded.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_archive_hits() { return total_compute_archive_hits.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_archive_misses() { return total_compute_archive_misses.load(std::memory_order_relaxed); }
	static uint64_t get_total_compute_archive_additions() { return total_compute_archive_additions.load(std::memory_order_relaxed); }
	static uint64_t get_total_render_archive_hits() { return total_render_archive_hits.load(std::memory_order_relaxed); }
	static uint64_t get_total_render_archive_misses() { return total_render_archive_misses.load(std::memory_order_relaxed); }
	bool is_pipeline_archive_active() const { return archive_active.load(std::memory_order_acquire); }
	bool is_compute_archive_active() const { return compute_archive_active.load(std::memory_order_acquire); }
#ifdef TESTS_ENABLED
	static constexpr uint32_t test_get_archive_warmup_idle_frames() { return ARCHIVE_WARMUP_IDLE_FRAMES; }
	static constexpr uint32_t test_get_archive_warmup_min_frames() { return ARCHIVE_WARMUP_MIN_FRAMES; }
	static constexpr uint32_t test_get_archive_warmup_max_frames() { return ARCHIVE_WARMUP_MAX_FRAMES; }
	static constexpr uint32_t test_get_archive_warmup_max_pipelines() { return ARCHIVE_WARMUP_MAX_PIPELINES; }
	static constexpr uint32_t test_get_archive_warmup_max_compute_pipelines() { return ARCHIVE_WARMUP_MAX_COMPUTE_PIPELINES; }
	static constexpr uint32_t test_get_compute_archive_flush_idle_frames() { return COMPUTE_ARCHIVE_FLUSH_IDLE_FRAMES; }
	static constexpr uint32_t test_get_compute_archive_warmup_max_frames() { return COMPUTE_ARCHIVE_WARMUP_MAX_FRAMES; }
	uint32_t test_get_render_archive_added_pipelines() {
		MutexLock lock(archive_mutex);
		return archive_added_pipelines;
	}
	uint32_t test_get_render_archive_count() {
		MutexLock lock(archive_mutex);
		return archive_count;
	}
	void test_note_compute_archive_addition() {
		MutexLock lock(compute_archive_mutex);
		if (compute_archive) {
			++compute_archive_added_pipelines;
		}
	}
	void test_step_pipeline_archive_frame(uint32_t p_frames_drawn, bool p_simulate_activity) {
		if (p_simulate_activity) {
			(void)_acquire_pipeline_archive();
		}
		_maybe_release_pipeline_archive(p_frames_drawn);
	}
	void test_step_compute_archive_frame(bool p_simulate_activity) {
		if (p_simulate_activity) {
			(void)_ensure_compute_archive(false);
			MutexLock lock(compute_archive_mutex);
			if (compute_archive) {
				compute_archive_activity_this_frame = true;
			}
		}
		_maybe_flush_compute_archive();
	}
	bool test_record_pipeline_archive_addition(bool p_is_compute) {
		NS::SharedPtr<MTL::BinaryArchive> local_archive = _acquire_pipeline_archive();
		if (!local_archive || !_can_add_to_pipeline_archive(local_archive.get(), p_is_compute)) {
			return false;
		}
		_record_pipeline_archive_addition(local_archive.get(), p_is_compute);
		return true;
	}
	uint64_t test_get_pipeline_archive_serialize_calls() const {
		return archive_serialize_calls.load(std::memory_order_acquire);
	}
	uint32_t test_get_compute_pso_cache_size() {
		MutexLock lock(pipeline_state_cache_mutex);
		return compute_pso_cache.size();
	}
	uint32_t test_get_warm_lazy_library_count() {
		MutexLock lock(warm_lazy_libraries_mutex);
		return warm_lazy_libraries.size() + warm_render_lazy_libraries.size();
	}
	uint32_t test_get_warm_compute_lazy_library_count() {
		MutexLock lock(warm_lazy_libraries_mutex);
		return warm_lazy_libraries.size();
	}
	uint32_t test_get_warm_render_lazy_library_count() {
		MutexLock lock(warm_lazy_libraries_mutex);
		return warm_render_lazy_libraries.size();
	}
	String test_get_pipeline_cache_fingerprint() const {
		return _pipeline_cache_fingerprint();
	}
	String test_get_pipeline_cache_path() const {
		return _pipeline_get_cache_path();
	}
	String test_get_compute_cache_path() const {
		return _pipeline_get_compute_cache_path();
	}
	bool test_is_archive_disk_write_disabled() const {
		return archive_disk_write_disabled.load(std::memory_order_acquire);
	}
	bool test_is_compute_archive_disk_write_disabled() const {
		return compute_archive_disk_write_disabled.load(std::memory_order_acquire);
	}
	uint64_t test_get_archive_rotations() const {
		return archive_rotations.load(std::memory_order_acquire);
	}
	uint64_t test_get_compute_archive_rotations() const {
		return compute_archive_rotations.load(std::memory_order_acquire);
	}
	bool test_is_render_archive_released_after_warmup() const {
		return archive_released_after_warmup.load(std::memory_order_acquire);
	}
	bool test_is_compute_archive_released_after_warmup() const {
		return compute_archive_released_after_warmup.load(std::memory_order_acquire);
	}
	bool test_is_render_archive_ram_released() const {
		return archive_ram_released.load(std::memory_order_acquire);
	}
	bool test_is_compute_archive_ram_released() const {
		return compute_archive_ram_released.load(std::memory_order_acquire);
	}
	uint64_t test_get_archive_layer_overflows() const {
		return archive_layer_overflows.load(std::memory_order_acquire);
	}
	uint64_t test_get_compute_archive_layer_overflows() const {
		return compute_archive_layer_overflows.load(std::memory_order_acquire);
	}
	void test_set_archive_caps(uint64_t p_render_max_bytes, uint64_t p_compute_max_bytes) {
		archive_max_bytes = p_render_max_bytes;
		compute_archive_max_disk_bytes = p_compute_max_bytes;
	}
	void test_force_serialize_render_archive() {
		NS::SharedPtr<MTL::BinaryArchive> local_archive;
		uint32_t local_count = 0;
		{
			MutexLock lock(archive_mutex);
			local_archive = archive;
			local_count = archive_count;
		}
		if (local_archive) {
			_serialize_archive_to_path(local_archive.get(), _pipeline_get_cache_path(), local_count);
		}
	}
	void test_force_serialize_compute_archive() {
		NS::SharedPtr<MTL::BinaryArchive> local_archive;
		{
			MutexLock lock(compute_archive_mutex);
			local_archive = compute_archive;
		}
		if (local_archive) {
			_serialize_compute_archive_to_path(local_archive.get(), _pipeline_get_compute_cache_path());
		}
	}
	static bool test_failed_pso_negative_cache_and_library_errors(String &r_error);
#endif

private:
	/*********************/
	/**** BOOKKEEPING ****/
	/*********************/

	using VersatileResource = VersatileResourceTemplate<
			BufferInfo,
			TextureInfo>;
	PagedAllocator<VersatileResource, true> resources_allocator;

	/******************/

public:
	RenderingDeviceDriverMetal(RenderingContextDriverMetal *p_context_driver);
	~RenderingDeviceDriverMetal();
};

// Defined outside because we need to forward declare it in metal3_objects.h
struct API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) MetalBufferDynamicInfo : public RenderingDeviceDriverMetal::BufferInfo {
	uint64_t size_bytes; // Contains the real buffer size / frame_count.
	uint32_t next_frame_index(uint32_t p_frame_count) {
		// This is the next frame index to use for this buffer.
		_frame_idx = (_frame_idx + 1u) % p_frame_count;
		return _frame_idx;
	}
#ifdef DEBUG_ENABLED
	// For tracking that a persistent buffer isn't mapped twice in the same frame.
	uint64_t last_frame_mapped = 0;
#endif
};
