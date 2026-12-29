/**************************************************************************/
/*  metal_allocator.h                                                     */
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

#include "core/os/spin_lock.h"
#include "core/templates/local_vector.h"

#include <thirdparty/offset_allocator/offsetAllocator.hpp>

#include <Metal/Metal.hpp>

#include <atomic>

/// SSOT check for tight-RAM iOS devices (4 GB and 6 GB iPhones with
/// recommendedMaxWorkingSetSize <= 4.5 GiB, e.g. iPhone 13 / 13 Pro), while
/// keeping 8 GB+ iPhone 15/16 Pro & iPad Pro in full-capacity mode.
_FORCE_INLINE_ bool metal_is_tight_ios_device(MTL::Device *p_device) {
#if defined(IOS_ENABLED)
	return p_device != nullptr && p_device->recommendedMaxWorkingSetSize() <= (4608ull << 20);
#else
	(void)p_device;
	return false;
#endif
}

/// Opaque allocation handle. POOL entries reference a pool block plus the
/// OffsetAllocator range (in 256-byte units); DEDICATED entries own a
/// single-resource placement heap. INVALID means there is nothing to return
/// to the allocator (passthrough allocations, committed resources, texture
/// views, external imports).
struct MetalAllocation {
	enum class Kind : uint8_t {
		INVALID,
		POOL,
		DEDICATED,
	};

	Kind kind = Kind::INVALID;
	uint8_t pool = 0;
	uint32_t block = 0; // POOL only.
	OffsetAllocator::Allocation alloc; // POOL only.
	MTL::Heap *heap = nullptr; // DEDICATED only.

	_FORCE_INLINE_ bool is_valid() const { return kind != Kind::INVALID; }
	_FORCE_INLINE_ void invalidate() {
		kind = Kind::INVALID;
		heap = nullptr;
	}
};

struct MetalBuffer {
	NS::SharedPtr<MTL::Buffer> buffer;
	MetalAllocation allocation;
};

struct MetalTexture {
	NS::SharedPtr<MTL::Texture> texture;
	MetalAllocation allocation;
};

#ifdef DEBUG_ENABLED
struct MetalAllocatorStats {
	/// Live statistics for the associated pool.
	struct Pool {
		uint64_t reserved_bytes = 0;
		uint64_t used_bytes = 0;
		// The number of blocks.
		uint32_t block_count = 0;
		// Total number of allocations.
		uint32_t allocation_count = 0;
		// Total number of dedicated heaps.
		uint32_t dedicated_count = 0;
		// Total size of dedicated heaps.
		uint64_t dedicated_bytes = 0;
	};
	static constexpr uint32_t POOL_COUNT = 6;
	Pool pools[POOL_COUNT];
};
#endif

/// Abstract allocation interface for the Metal driver. The driver holds a
/// single instance selected by sync mode.
class API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) MetalAllocator {
public:
	static MetalAllocator *create(MTL::Device *p_device, bool p_use_heaps, bool p_local_device = false);
	virtual ~MetalAllocator() = default;

	virtual MetalBuffer new_buffer(NS::UInteger p_length, MTL::ResourceOptions p_options) = 0;
	struct TextureAllocationQuote {
		uint64_t native_requirement = 0, owner_reservation = 0, alignment = 0;
		bool dedicated = false;
	};
	virtual bool texture_allocation_quote(const MTL::TextureDescriptor *p_desc, TextureAllocationQuote &r_quote) {
		r_quote = {};
		return false;
	}
	virtual MetalTexture new_texture(const MTL::TextureDescriptor *p_desc) = 0;
	virtual void free_buffer(MetalBuffer &p_buffer) = 0;
	virtual void free_texture(MetalTexture &p_texture) = 0;

	virtual MTL::Heap *create_aliasing_heap(uint64_t p_size, bool p_hazard_tracked) = 0;
	virtual void free_aliasing_heap(MTL::Heap *p_heap) = 0;

	/// Appends all active live heaps to r_heaps and returns the generation the
	/// snapshot corresponds to. The generation increments whenever an active heap
	/// is created, destroyed, or transitions between active and idle; callers
	/// cache their heap arrays against it.
	virtual uint64_t get_heaps(LocalVector<MTL::Heap *> &r_heaps) = 0;
	virtual uint64_t get_heap_generation() const = 0;

	/// Advances the idle-eviction epoch (e.g. at command-buffer frame boundaries)
	/// and reclaims stale recycled buffers and idle empty placement heaps.
	/// When p_force is true (OOM recovery or OS memory warning), evicts all
	/// recycled buffers and releases all empty blocks immediately.
	virtual void trim_idle(bool p_force = false) { (void)p_force; }

#ifdef DEBUG_ENABLED
	virtual void get_stats(MetalAllocatorStats &r_stats) = 0;
#endif
};

/// Passthrough: forwards to MTL::Device, returns empty allocation handles.
/// Used in hazard tracking mode. Behavior identical to the pre-allocator
/// driver.
class API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) MetalDeviceAllocator final : public MetalAllocator {
	MTL::Device *device = nullptr;

public:
	explicit MetalDeviceAllocator(MTL::Device *p_device) :
			device(p_device) {}

	MetalBuffer new_buffer(NS::UInteger p_length, MTL::ResourceOptions p_options) override;
	MetalTexture new_texture(const MTL::TextureDescriptor *p_desc) override;
	void free_buffer(MetalBuffer &p_buffer) override;
	void free_texture(MetalTexture &p_texture) override;
	MTL::Heap *create_aliasing_heap(uint64_t p_size, bool p_hazard_tracked) override;
	void free_aliasing_heap(MTL::Heap *p_heap) override;
	uint64_t get_heaps(LocalVector<MTL::Heap *> &r_heaps) override;
	uint64_t get_heap_generation() const override;
#ifdef DEBUG_ENABLED
	void get_stats(MetalAllocatorStats &r_stats) override;
#endif
};

/// Placement-heap suballocator for barriers mode. Six pools keyed by storage
/// mode (+ CPU cache mode for the write-combined pool) and size class:
/// allocations <= 128 KiB route to dedicated 2 MiB small-object sub-pools so
/// tiny long-lived buffers never pin 8 MiB transient heaps; resources larger
/// than half a pool's preferred block size get a dedicated single-resource heap.
class API_AVAILABLE(macos(11.0), ios(14.0), tvos(14.0)) MetalHeapAllocator final : public MetalAllocator {
public:
	enum PoolIndex : uint32_t {
		POOL_PRIVATE = 0, // StorageModePrivate (> 128 KiB); memoryless textures also land here.
		POOL_SHARED = 1, // StorageModeShared, default CPU cache (> 128 KiB).
		POOL_SHARED_WC = 2, // StorageModeShared, write-combined CPU cache (> 128 KiB).
		POOL_PRIVATE_SMALL = 3, // StorageModePrivate (<= 128 KiB).
		POOL_SHARED_SMALL = 4, // StorageModeShared, default CPU cache (<= 128 KiB).
		POOL_SHARED_WC_SMALL = 5, // StorageModeShared, write-combined CPU cache (<= 128 KiB).
		POOL_COUNT = 6,
	};

	/// Allocations up to this size (in bytes) route to the small-object sub-pools
	/// (2 MiB blocks on main device, 1 MiB on local device) instead of regular
	/// 8 MiB blocks.
	static constexpr uint64_t SMALL_ALLOC_THRESHOLD = 128ull * 1024;
	/// Number of idle trim epochs before stale recycled buffers are evicted.
	static constexpr uint64_t RECYCLE_IDLE_EPOCHS = 3;
	/// Number of idle trim epochs before empty regular blocks are released and
	/// empty small blocks are marked MTL::PurgeableStateEmpty.
	static constexpr uint64_t EMPTY_BLOCK_IDLE_EPOCHS = 4;
	/// Faster idle eviction for GPU-private pools (buffers & textures) so transient
	/// particle SSBO heaps and empty private texture heaps reclaim promptly.
	static constexpr uint64_t PRIVATE_RECYCLE_IDLE_EPOCHS = 2;
	static constexpr uint64_t PRIVATE_EMPTY_BLOCK_IDLE_EPOCHS = 2;
	// Must exceed max in-flight command buffers (frame_queue_size = 3) so a heap
	// passed to useHeaps() is never marked volatile while still in use by the GPU.
	static constexpr uint64_t PRIVATE_EMPTY_PURGE_IDLE_EPOCHS = 4;

	/// The smallest allocation the allocator works in, in bytes. OffsetAllocator
	/// hands out ranges in whole units, so every offset is a multiple of 256,
	/// which satisfies the alignment of every resource on Apple silicon
	/// (buffers report 256, textures 128) with no per-allocation padding.
	/// Should a format ever report more than 256, _pool_allocate defends
	/// itself by overallocating and rounding the offset up.
	static constexpr uint64_t UNIT = 256;
	/// How many allocations one block can hold at once. OffsetAllocator
	/// asks for this up front (its default is 128K) because it allocates
	/// all of its bookkeeping in one go, at about 32 bytes per entry.
	///
	/// 16K entries costs about 512 KiB of bookkeeping per block instead of
	/// 4 MiB at the default.
	static constexpr uint32_t MAX_ALLOCS_PER_BLOCK = 16384;

private:
	struct Block {
		NS::SharedPtr<MTL::Heap> heap;
		OffsetAllocator::Allocator *metadata = nullptr;
		// The number of live allocations in this block (including recycled buffers).
		uint32_t live = 0;
		// Subset of `live` currently sitting idle in pool.recycled_buffers.
		uint32_t recycled_count = 0;
		// Monotonic idle epoch recorded when `live` reached 0.
		uint64_t empty_epoch = 0;
		// True when an empty cached block has been marked MTL::PurgeableStateEmpty.
		bool purgeable_empty = false;
	};

	struct RecycledBuffer {
		uint64_t length = 0;
		MTL::ResourceOptions options = 0;
		uint64_t recycle_epoch = 0;
		MetalBuffer buffer;
	};

	static constexpr uint32_t MAX_RECYCLED_BUFFERS_PER_POOL = 64;
	uint64_t _max_recycled_bytes(uint32_t p_pool) const;

	struct Pool {
		SpinLock mutex;
		LocalVector<Block> blocks;
		LocalVector<MTL::Heap *> dedicated_heaps; // Owned (+1) refs, for get_heaps enumeration.
		LocalVector<RecycledBuffer> recycled_buffers;
		uint64_t recycled_bytes = 0;
#ifdef DEBUG_ENABLED
		MetalAllocatorStats::Pool stats;
#endif
		uint32_t empty_blocks = 0;
	};

	std::atomic<uint64_t> buffer_recycle_hits{ 0 };
	static std::atomic<uint64_t> total_buffer_recycle_hits;

	MTL::Device *device = nullptr;
	bool local_device = false;
	Pool pools[POOL_COUNT];
	/// Incremented each time an active heap is created, destroyed, or transitions
	/// between active and idle so clients know when to refresh residency.
	std::atomic<uint64_t> generation = 1;
	/// Monotonic epoch incremented on trim_idle() for idle-age eviction.
	std::atomic<uint64_t> idle_epoch{ 0 };

	uint64_t _preferred_block_size(uint32_t p_pool) const;
	static bool _is_small_pool(uint32_t p_pool);
	static bool _is_private_pool(uint32_t p_pool);
	static bool _pool_allocation_units(uint64_t p_size, uint64_t p_align, uint32_t &r_units);
	static uint32_t _pool_for_options(MTL::ResourceOptions p_options);
	static uint32_t _pool_for_texture(const MTL::TextureDescriptor *p_desc, uint64_t p_size);
	NS::SharedPtr<MTL::Heap> _create_heap(uint32_t p_pool, uint64_t p_size);
	/// Attempts to allocate p_units from an existing block in p_pool_ref (caller must hold p_pool_ref.mutex).
	bool _try_alloc_existing_block_locked(Pool &p_pool_ref, uint32_t p_pool, uint32_t p_units, uint64_t p_align, MetalAllocation &r_allocation, MTL::Heap *&r_heap, uint64_t &r_offset);
	/// Allocates p_size bytes aligned to p_align from pool p_pool.
	/// On success fills r_allocation (Kind::POOL), r_heap and r_offset.
	bool _pool_allocate(uint32_t p_pool, uint64_t p_size, uint64_t p_align, MetalAllocation &r_allocation, MTL::Heap *&r_heap, uint64_t &r_offset);
	/// Creates a dedicated single-resource heap (Kind::DEDICATED).
	bool _dedicated_allocate(uint32_t p_pool, uint64_t p_size, MetalAllocation &r_allocation, MTL::Heap *&r_heap);
	void _free_allocation(MetalAllocation &p_allocation);

public:
	explicit MetalHeapAllocator(MTL::Device *p_device, bool p_local_device = false) :
			device(p_device), local_device(p_local_device) {}
	~MetalHeapAllocator() override;
	static uint32_t select_pool(MTL::ResourceOptions p_options, uint64_t p_length);
	uint64_t preferred_block_size_for_pool(uint32_t p_pool) const { return _preferred_block_size(p_pool); }

	MetalBuffer new_buffer(NS::UInteger p_length, MTL::ResourceOptions p_options) override;
	bool texture_allocation_quote(const MTL::TextureDescriptor *p_desc, TextureAllocationQuote &r_quote) override;
	MetalTexture new_texture(const MTL::TextureDescriptor *p_desc) override;
	void free_buffer(MetalBuffer &p_buffer) override;
	void free_texture(MetalTexture &p_texture) override;
	MTL::Heap *create_aliasing_heap(uint64_t p_size, bool p_hazard_tracked) override;
	void free_aliasing_heap(MTL::Heap *p_heap) override;
	uint64_t get_heaps(LocalVector<MTL::Heap *> &r_heaps) override;
	uint64_t get_heap_generation() const override;
	void trim_idle(bool p_force = false) override;
	uint64_t get_buffer_recycle_hits() const { return buffer_recycle_hits.load(std::memory_order_relaxed); }
	static uint64_t get_total_buffer_recycle_hits() { return total_buffer_recycle_hits.load(std::memory_order_relaxed); }
#ifdef DEBUG_ENABLED
	void get_stats(MetalAllocatorStats &r_stats) override;
#endif
#ifdef TESTS_ENABLED
	bool test_is_sole_block_purgeable_empty(uint32_t p_pool);
#endif
};
