/**************************************************************************/
/*  gdextension_qualification_child_history.h                             */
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

#include "core/error/error_list.h"
#include "core/error/error_macros.h"
#include "core/os/memory.h"
#include "core/templates/hash_map.h"
#include "core/templates/local_vector.h"

#include <cstdint>
#include <cstring>
#include <type_traits>
#if (defined(__APPLE__) || defined(__linux__))
#include <sys/mman.h>
#endif

namespace GDExtensionDeviceExit {
// Exact immutable origins belonging to the original bridge child table. The
// caller holds Registry::mutex. This storage never issues identities, performs
// native ACK, or grants allocation/account authority.
template <typename Origin, uint32_t Capacity>
class QualificationChildHistory {
public:
	struct Entry {
		Origin origin = {};
		uint64_t serial = 0;
		uint64_t retire_serial = 0; // Nonzero only after native ACK AND metadata pins return.
	};
	static constexpr uint32_t CAPACITY = Capacity;

private:
	static_assert(Capacity > 0 && Capacity <= SIZE_MAX / sizeof(Entry));
	static_assert(std::is_trivially_copyable_v<Origin> && std::is_trivially_destructible_v<Origin> && std::is_trivially_default_constructible_v<Origin>);
	Entry *entries = nullptr;
	bool entries_mmap = false;
	uint32_t occupied = 0;
	uint32_t retired = 0;
	uint32_t next_fresh = 0;
	LocalVector<uint32_t> free_slots;
	LocalVector<uint32_t> retired_slots;
	HashMap<uint32_t, uint32_t> retired_pos;
	HashMap<uint64_t, LocalVector<uint32_t>> retired_by_hash;
	HashMap<uint32_t, uint64_t> retired_slot_hash;
	struct RetiredFifoEntry {
		uint32_t index = 0;
		uint64_t retire_serial = 0;
	};
	LocalVector<RetiredFifoEntry> retired_fifo;
	uint32_t retired_fifo_head = 0;
	uint32_t retired_fifo_count = 0;

	void _push_retired_fifo(uint32_t p_index, uint64_t p_retire_serial) {
		if (retired_fifo.is_empty()) {
			retired_fifo.resize(64);
			retired_fifo_head = 0;
			retired_fifo_count = 0;
		} else if (retired_fifo_count == retired_fifo.size()) {
			// Compact out any entries already reclaimed out-of-order before growing.
			const uint32_t cap = retired_fifo.size();
			LocalVector<RetiredFifoEntry> compacted;
			compacted.reserve(retired);
			for (uint32_t i = 0; i < retired_fifo_count; ++i) {
				const RetiredFifoEntry &e = retired_fifo[(retired_fifo_head + i) % cap];
				if (entries && e.index < Capacity && entries[e.index].serial && entries[e.index].retire_serial == e.retire_serial) {
					compacted.push_back(e);
				}
			}
			const uint32_t live_count = compacted.size();
			uint32_t new_cap = cap;
			if (live_count >= new_cap) {
				new_cap = cap * 2u;
			}
			retired_fifo.resize(new_cap);
			for (uint32_t i = 0; i < live_count; ++i) {
				retired_fifo[i] = compacted[i];
			}
			retired_fifo_head = 0;
			retired_fifo_count = live_count;
		}
		const uint32_t tail = (retired_fifo_head + retired_fifo_count) % retired_fifo.size();
		retired_fifo[tail] = { p_index, p_retire_serial };
		++retired_fifo_count;
	}

	void _release_slot(uint32_t p_index) {
		if (occupied == 0) {
			next_fresh = 0;
			free_slots.clear();
		} else if (p_index + 1 == next_fresh) {
			--next_fresh;
		} else {
			free_slots.push_back(p_index);
		}
	}

	void _untrack_retired(uint32_t p_index) {
		uint32_t *pos_ptr = retired_pos.getptr(p_index);
		CRASH_COND(!pos_ptr);
		const uint32_t pos = *pos_ptr;
		const uint32_t last_pos = retired_slots.size() - 1;
		CRASH_COND(pos > last_pos || retired_slots[pos] != p_index);
		if (pos != last_pos) {
			const uint32_t moved_index = retired_slots[last_pos];
			retired_slots[pos] = moved_index;
			retired_pos[moved_index] = pos;
		}
		retired_slots.resize(last_pos);
		retired_pos.erase(p_index);
		if (uint64_t *hash_ptr = retired_slot_hash.getptr(p_index)) {
			const uint64_t key_hash = *hash_ptr;
			LocalVector<uint32_t> *bucket = retired_by_hash.getptr(key_hash);
			CRASH_COND(!bucket);
			const bool removed = bucket->erase_unordered(p_index);
			CRASH_COND(!removed);
			if (bucket->is_empty()) {
				retired_by_hash.erase(key_hash);
			}
			retired_slot_hash.erase(p_index);
		}
		CRASH_COND(retired_slots.size() != retired || retired_pos.size() != retired);
		if (retired == 0) {
			retired_fifo_head = 0;
			retired_fifo_count = 0;
		}
	}

public:
	QualificationChildHistory() = default;
	QualificationChildHistory(const QualificationChildHistory &) = delete;
	QualificationChildHistory &operator=(const QualificationChildHistory &) = delete;
	~QualificationChildHistory() {
		if (entries) {
#if (defined(__APPLE__) || defined(__linux__)) && (defined(MAP_ANONYMOUS) || defined(MAP_ANON))
			if (entries_mmap) {
				::munmap(entries, size_t(allocation_payload_bytes()));
				entries = nullptr;
				entries_mmap = false;
				return;
			}
#endif
			Memory::free_static(entries, false);
			entries = nullptr;
		}
	}
	uint32_t used_count() const { return occupied; }
	uint32_t retired_count() const { return retired; }
	static constexpr uint64_t allocation_payload_bytes() { return uint64_t(Capacity) * sizeof(Entry); }
	static constexpr uint64_t allocation_request_bytes() {
		return allocation_payload_bytes()
#ifdef DEBUG_ENABLED
				+ Memory::DATA_OFFSET
#endif
				;
	}
	uint64_t allocated_bytes() const {
		if (!entries) {
			return 0;
		}
		return entries_mmap ? allocation_payload_bytes() : allocation_request_bytes();
	}
	// This pre-effect preparation may allocate the one fixed arena. begin() is
	// committed under the same Registry lock before the first native call.
	// prepare() is non-destructive so callers that abort before begin() do not
	// leak free slots.
	Error prepare(uint32_t &r_index) {
		r_index = UINT32_MAX;
		if (occupied == Capacity) {
			return ERR_PARAMETER_RANGE_ERROR;
		}
		if (!entries) {
			const size_t payload_bytes = size_t(allocation_payload_bytes());
#if (defined(__APPLE__) || defined(__linux__)) && (defined(MAP_ANONYMOUS) || defined(MAP_ANON))
			if (payload_bytes >= 65536u && alignof(Entry) <= 4096u) {
				// Demand-paged anonymous zero memory: Entry is trivially copyable/destructible
				// and zero-initializable, so untouched capacity incurs zero dirty RSS.
#ifdef MAP_ANONYMOUS
				constexpr int kMapAnonFlag = MAP_ANONYMOUS;
#else
				constexpr int kMapAnonFlag = MAP_ANON;
#endif
				void *mapped = ::mmap(nullptr, payload_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | kMapAnonFlag, -1, 0);
				if (mapped == MAP_FAILED) {
					return ERR_OUT_OF_MEMORY;
				}
				if ((reinterpret_cast<uintptr_t>(mapped) % alignof(Entry)) != 0u) {
					::munmap(mapped, payload_bytes);
					return ERR_OUT_OF_MEMORY;
				}
				entries = static_cast<Entry *>(mapped);
				entries_mmap = true;
			} else
#endif
			{
				void *raw = Memory::alloc_static(payload_bytes, false);
				if (!raw) {
					return ERR_OUT_OF_MEMORY;
				}
				std::memset(raw, 0, payload_bytes);
				entries = static_cast<Entry *>(raw);
				entries_mmap = false;
			}
		}
		if (!free_slots.is_empty()) {
			const uint32_t candidate = free_slots[free_slots.size() - 1];
			CRASH_COND(candidate >= Capacity || entries[candidate].serial);
			r_index = candidate;
			return OK;
		}
		CRASH_COND(next_fresh >= Capacity || entries[next_fresh].serial);
		r_index = next_fresh;
		return OK;
	}
	void begin(uint32_t p_index, const Origin &p_origin, uint64_t p_serial) {
		CRASH_COND(!entries || p_index >= Capacity || !p_serial || entries[p_index].serial || occupied == Capacity);
		if (!free_slots.is_empty() && free_slots[free_slots.size() - 1] == p_index) {
			free_slots.resize(free_slots.size() - 1);
		} else if (p_index == next_fresh) {
			++next_fresh;
		} else if (p_index < next_fresh) {
			const bool removed = free_slots.erase_unordered(p_index);
			CRASH_COND(!removed);
		} else {
			for (uint32_t i = next_fresh; i < p_index; ++i) {
				free_slots.push_back(i);
			}
			next_fresh = p_index + 1;
		}
		std::memcpy(&entries[p_index].origin, &p_origin, sizeof(Origin));
		entries[p_index].serial = p_serial;
		entries[p_index].retire_serial = 0;
		++occupied;
	}
	// Only the original definitive no-native-result rollback may discard a live
	// reservation. Once cold, an origin remains exact until original bridge close.
	void discard(uint32_t p_index, uint64_t p_serial) {
		CRASH_COND(!entries || p_index >= Capacity || !p_serial || entries[p_index].serial != p_serial || entries[p_index].retire_serial || !occupied);
		entries[p_index] = {};
		--occupied;
		_release_slot(p_index);
	}
	void archive_retired_origin(uint32_t p_index, uint64_t p_serial, uint64_t p_retire_serial, uint64_t p_key_hash = 0) {
		CRASH_COND(!entries || p_index >= Capacity || !p_serial || !p_retire_serial || entries[p_index].serial != p_serial || entries[p_index].retire_serial);
		entries[p_index].retire_serial = p_retire_serial;
		const uint32_t pos = retired_slots.size();
		retired_slots.push_back(p_index);
		retired_pos.insert(p_index, pos);
		if (p_key_hash != 0) {
			retired_by_hash[p_key_hash].push_back(p_index);
			retired_slot_hash.insert(p_index, p_key_hash);
		}
		++retired;
		_push_retired_fifo(p_index, p_retire_serial);
		CRASH_COND(retired_slots.size() != retired || retired_pos.size() != retired);
	}
	// Only the original collector may call this after its complete hot-child
	// eligibility proof. This is distinct from definitive no-result rollback.
	void release_collected(uint32_t index, uint64_t serial) {
		CRASH_COND(!entries || index >= Capacity || !serial || entries[index].serial != serial || entries[index].retire_serial || !occupied);
		entries[index] = {};
		--occupied;
		_release_slot(index);
	}
	// A bounded scan step returns only an already-cold credit, never a live cell.
	template <typename Predicate>
	void reclaim_cold(uint32_t index, Predicate match) {
		CRASH_COND(index >= Capacity);
		if (entries && retired && entries[index].serial && entries[index].retire_serial && match(entries[index].origin)) {
			entries[index] = {};
			CRASH_COND(!occupied);
			--occupied;
			--retired;
			_untrack_retired(index);
			_release_slot(index);
		}
	}
	// FIFO-reclaim the oldest already-cold entries down to p_max_retired, keeping
	// all retired maps/buckets consistent and ignoring entries already reclaimed out-of-order.
	uint32_t reclaim_oldest_retired(uint32_t p_max_retired) {
		if (!entries || retired <= p_max_retired) {
			return 0;
		}
		uint32_t reclaimed = 0;
		const uint32_t cap = retired_fifo.size();
		while (retired > p_max_retired && retired_fifo_count > 0 && cap > 0) {
			const RetiredFifoEntry entry = retired_fifo[retired_fifo_head];
			retired_fifo_head = (retired_fifo_head + 1u) % cap;
			--retired_fifo_count;
			if (entry.index < Capacity && entries[entry.index].serial && entries[entry.index].retire_serial == entry.retire_serial) {
				entries[entry.index] = {};
				CRASH_COND(!occupied);
				--occupied;
				--retired;
				_untrack_retired(entry.index);
				_release_slot(entry.index);
				++reclaimed;
			}
		}
		return reclaimed;
	}
	template <typename Predicate>
	const Entry *find_retired(Predicate p_match) const {
		if (!entries || retired == 0) {
			return nullptr;
		}
		const uint32_t count = retired_slots.size();
		const uint32_t *slots = retired_slots.ptr();
		for (uint32_t i = 0; i < count; ++i) {
			const uint32_t idx = slots[i];
			if (p_match(entries[idx].origin)) {
				return &entries[idx];
			}
		}
		return nullptr;
	}
	template <typename Predicate>
	const Entry *find_retired_by_hash(uint64_t p_key_hash, Predicate p_match) const {
		if (!entries || retired == 0) {
			return nullptr;
		}
		if (p_key_hash == 0) {
			return find_retired(p_match);
		}
		if (const LocalVector<uint32_t> *bucket = retired_by_hash.getptr(p_key_hash)) {
			const uint32_t count = bucket->size();
			const uint32_t *slots = bucket->ptr();
			for (uint32_t i = 0; i < count; ++i) {
				const uint32_t idx = slots[i];
				if (p_match(entries[idx].origin)) {
					return &entries[idx];
				}
			}
		}
		if (retired_slot_hash.size() < retired) {
			return find_retired(p_match);
		}
		return nullptr;
	}
	uint32_t retired_hash_bucket_count() const { return retired_by_hash.size(); }
};
} // namespace GDExtensionDeviceExit
