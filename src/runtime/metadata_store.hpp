#pragma once
/// @file metadata_store.hpp
/// @brief Per-allocation metadata kept separate from user data.

#include "size_classes.hpp"
#include <cstdint>
#include <cstddef>
#include <atomic>
#include <mutex>
#include <vector>
#include <optional>
#include <array>
#include <vector>

namespace fragmentx {
namespace runtime {

/// @brief Record stored for every live allocation.
struct AllocationRecord {
  void*       ptr              = nullptr;
  std::size_t requested_size   = 0;
  std::size_t allocated_size   = 0;
  uint32_t    arena_id         = 0;
  uint32_t    size_class_index = 0;
  std::size_t alignment        = 0;
};

/// @brief Thread-safe hash map from allocation address to AllocationRecord.
///
/// Uses open addressing with power-of-2 table size and linear probing.
/// Tombstone deletion for removed entries.
class MetadataStore {
public:
  struct ProbeDiagnostics {
    std::size_t table_slots = 0;
    std::size_t live_entries = 0;
    std::size_t tombstones = 0;
    std::size_t successful_probe_total = 0;
    std::size_t successful_probe_max = 0;
    std::size_t successful_probe_p95 = 0;
  };

  explicit MetadataStore(std::size_t initial_capacity = 65536);
  ~MetadataStore();

  MetadataStore(const MetadataStore&)            = delete;
  MetadataStore& operator=(const MetadataStore&) = delete;

  /// @brief Insert or update a record. Thread-safe.
  void insert(void* ptr, const AllocationRecord& record);

  /// @brief Look up a copy of the record. Empty if the pointer is not found.
  [[nodiscard]] std::optional<AllocationRecord> lookup(void* ptr) const;

  /// @brief Remove a record. Returns false if not found.
  bool remove(void* ptr);

  /// @brief Atomically retrieve and remove a record under one lock.
  [[nodiscard]] std::optional<AllocationRecord> take(void* ptr);

  /// @return Number of live records in the store.
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t total = 0;
    for (std::size_t i = 0; i < active_shards_; ++i)
      total += shards_[i].size.load(std::memory_order_relaxed);
    return total;
  }

  [[nodiscard]] std::size_t memory_usage_bytes() const noexcept;
  /// @brief Offline table/probe snapshot. This scans and locks each shard and
  ///        is intended for diagnostics, not the allocation hot path.
  [[nodiscard]] ProbeDiagnostics probe_diagnostics() const;

private:
  struct Slot {
    enum class State : uint8_t { Empty, Occupied, Tombstone };
    std::atomic<State>  state{State::Empty};
    void*               key   = nullptr;
    AllocationRecord    value = {};

    Slot() noexcept = default;
    Slot(const Slot& other) noexcept
        : state(other.state.load(std::memory_order_relaxed)), key(other.key), value(other.value) {}
    Slot& operator=(const Slot& other) noexcept {
      key = other.key;
      value = other.value;
      state.store(other.state.load(std::memory_order_relaxed), std::memory_order_relaxed);
      return *this;
    }
    Slot(Slot&& other) noexcept : Slot(other) {}
    Slot& operator=(Slot&& other) noexcept { return *this = other; }
  };

  static constexpr std::size_t MAX_SHARD_BITS = 10;
  static constexpr std::size_t SHARD_COUNT = 1U << MAX_SHARD_BITS;
  struct alignas(64) Shard {
    mutable std::mutex mutex;
    std::vector<Slot> table;
    std::atomic<std::size_t> size{0};
    // Number of slots ever used since the last rehash (live + tombstones).
    // Access is protected by mutex.
    std::size_t used_slots = 0;
  };

  [[nodiscard]] static std::uint64_t hash_pointer(void* ptr) noexcept;
  [[nodiscard]] static std::size_t find_slot(const Shard& shard, void* ptr,
                                              std::uint64_t hash,
                                              std::size_t shard_bits) noexcept;
  static void maybe_rehash(Shard& shard, std::size_t shard_bits);
  [[nodiscard]] Shard& shard_for_hash(std::uint64_t hash) noexcept;
  [[nodiscard]] const Shard& shard_for_hash(std::uint64_t hash) const noexcept;

  std::array<Shard, SHARD_COUNT> shards_;
  std::size_t active_shards_ = 1;
  std::size_t shard_bits_ = 0;
};

} // namespace runtime
} // namespace fragmentx

