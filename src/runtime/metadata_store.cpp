/// @file metadata_store.cpp
#include "metadata_store.hpp"

#include <algorithm>
#include <cassert>

namespace fragmentx::runtime {

namespace {
std::size_t table_capacity(std::size_t requested) {
  std::size_t capacity = 16;
  while (capacity < requested) capacity <<= 1U;
  return capacity;
}
} // namespace

MetadataStore::MetadataStore(std::size_t initial_capacity) {
  const std::size_t target_shards = std::max<std::size_t>(
      1, (initial_capacity + 63) / 64);
  while (active_shards_ < target_shards && active_shards_ < SHARD_COUNT) {
    active_shards_ <<= 1U;
    ++shard_bits_;
  }
  const std::size_t per_shard =
      (initial_capacity + active_shards_ - 1) / active_shards_;
  const std::size_t capacity = table_capacity(per_shard);
  for (std::size_t i = 0; i < active_shards_; ++i)
    shards_[i].table.resize(capacity);
}

MetadataStore::~MetadataStore() = default;

std::size_t MetadataStore::memory_usage_bytes() const noexcept {
  std::size_t bytes = sizeof(*this);
  for (std::size_t i = 0; i < active_shards_; ++i) {
    std::lock_guard<std::mutex> lock(shards_[i].mutex);
    bytes += shards_[i].table.capacity() * sizeof(Slot);
  }
  return bytes;
}

MetadataStore::ProbeDiagnostics MetadataStore::probe_diagnostics() const {
  ProbeDiagnostics diagnostics;
  std::vector<std::size_t> probes;
  probes.reserve(size());
  for (std::size_t shard_index = 0; shard_index < active_shards_; ++shard_index) {
    const Shard& shard = shards_[shard_index];
    std::lock_guard<std::mutex> lock(shard.mutex);
    diagnostics.table_slots += shard.table.size();
    for (std::size_t index = 0; index < shard.table.size(); ++index) {
      const Slot& slot = shard.table[index];
      const auto state = slot.state.load(std::memory_order_relaxed);
      if (state == Slot::State::Tombstone) {
        ++diagnostics.tombstones;
        continue;
      }
      if (state != Slot::State::Occupied) continue;
      ++diagnostics.live_entries;
      const std::uint64_t hash = hash_pointer(slot.key);
      const std::size_t mask = shard.table.size() - 1;
      const std::size_t start = static_cast<std::size_t>(hash >> shard_bits_) & mask;
      std::size_t distance = 0;
      while (((start + distance) & mask) != index &&
             distance < shard.table.size()) ++distance;
      const std::size_t probe_count = distance + 1;
      diagnostics.successful_probe_total += probe_count;
      diagnostics.successful_probe_max =
          std::max(diagnostics.successful_probe_max, probe_count);
      probes.push_back(probe_count);
    }
  }
  if (!probes.empty()) {
    const std::size_t p95_index = (probes.size() * 95 + 99) / 100 - 1;
    using ProbeIndex = std::vector<std::size_t>::difference_type;
    std::nth_element(probes.begin(), probes.begin() +
        static_cast<ProbeIndex>(p95_index), probes.end());
    diagnostics.successful_probe_p95 = probes[p95_index];
  }
  return diagnostics;
}


std::uint64_t MetadataStore::hash_pointer(void* ptr) noexcept {
  std::uint64_t hash = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ptr));
  hash ^= hash >> 33U;
  hash *= 0xff51afd7ed558ccdULL;
  hash ^= hash >> 33U;
  hash *= 0xc4ceb9fe1a85ec53ULL;
  hash ^= hash >> 33U;
  return hash;
}

MetadataStore::Shard& MetadataStore::shard_for_hash(std::uint64_t hash) noexcept {
  return shards_[static_cast<std::size_t>(hash) & (active_shards_ - 1)];
}

const MetadataStore::Shard& MetadataStore::shard_for_hash(std::uint64_t hash) const noexcept {
  return shards_[static_cast<std::size_t>(hash) & (active_shards_ - 1)];
}

std::size_t MetadataStore::find_slot(const Shard& shard, void* ptr,
                                     std::uint64_t hash,
                                     std::size_t shard_bits) noexcept {
  const std::size_t mask = shard.table.size() - 1;
  const std::size_t start = static_cast<std::size_t>(hash >> shard_bits) & mask;
  for (std::size_t probe = 0; probe < shard.table.size(); ++probe) {
    const std::size_t slot = (start + probe) & mask;
    const auto state = shard.table[slot].state.load(std::memory_order_relaxed);
    if (state == Slot::State::Empty) return slot;
    if (state == Slot::State::Occupied && shard.table[slot].key == ptr) return slot;
  }
  return shard.table.size();
}

void MetadataStore::insert(void* ptr, const AllocationRecord& record) {
  const std::uint64_t hash = hash_pointer(ptr);
  Shard& shard = shard_for_hash(hash);
  std::lock_guard<std::mutex> lock(shard.mutex);
  maybe_rehash(shard, shard_bits_);
  const std::size_t mask = shard.table.size() - 1;
  const std::size_t start = static_cast<std::size_t>(hash >> shard_bits_) & mask;
  std::size_t reusable_slot = shard.table.size();
  for (std::size_t probe = 0; probe < shard.table.size(); ++probe) {
    const std::size_t index = (start + probe) & mask;
    Slot& slot = shard.table[index];
    const auto state = slot.state.load(std::memory_order_relaxed);
    if (state == Slot::State::Occupied && slot.key == ptr) {
      slot.value = record;
      return;
    }
    if (state == Slot::State::Tombstone && reusable_slot == shard.table.size())
      reusable_slot = index;
    if (state == Slot::State::Empty) {
      const std::size_t destination = reusable_slot == shard.table.size()
          ? index : reusable_slot;
      Slot& target = shard.table[destination];
      shard.used_slots += static_cast<std::size_t>(
          reusable_slot == shard.table.size());
      target.key = ptr;
      target.value = record;
      target.state.store(Slot::State::Occupied, std::memory_order_release);
      shard.size.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
  if (reusable_slot != shard.table.size()) {
    Slot& target = shard.table[reusable_slot];
    target.key = ptr;
    target.value = record;
    target.state.store(Slot::State::Occupied, std::memory_order_release);
    shard.size.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  assert(false && "MetadataStore shard full after rehash");
}

std::optional<AllocationRecord> MetadataStore::lookup(void* ptr) const {
  const std::uint64_t hash = hash_pointer(ptr);
  const Shard& shard = shard_for_hash(hash);
  std::lock_guard<std::mutex> lock(shard.mutex);
  const std::size_t slot = find_slot(shard, ptr, hash, shard_bits_);
  if (slot >= shard.table.size()) return std::nullopt;
  if (shard.table[slot].state.load(std::memory_order_relaxed) != Slot::State::Occupied ||
      shard.table[slot].key != ptr) return std::nullopt;
  return shard.table[slot].value;
}

bool MetadataStore::remove(void* ptr) {
  const std::uint64_t hash = hash_pointer(ptr);
  Shard& shard = shard_for_hash(hash);
  std::lock_guard<std::mutex> lock(shard.mutex);
  const std::size_t mask = shard.table.size() - 1;
  const std::size_t start = static_cast<std::size_t>(hash >> shard_bits_) & mask;
  for (std::size_t probe = 0; probe < shard.table.size(); ++probe) {
    Slot& slot = shard.table[(start + probe) & mask];
    const auto state = slot.state.load(std::memory_order_relaxed);
    if (state == Slot::State::Empty) return false;
    if (state == Slot::State::Occupied && slot.key == ptr) {
      slot.state.store(Slot::State::Tombstone, std::memory_order_release);
      shard.size.fetch_sub(1, std::memory_order_relaxed);
      return true;
    }
  }
  return false;
}

std::optional<AllocationRecord> MetadataStore::take(void* ptr) {
  const std::uint64_t hash = hash_pointer(ptr);
  Shard& shard = shard_for_hash(hash);
  std::lock_guard<std::mutex> lock(shard.mutex);
  const std::size_t mask = shard.table.size() - 1;
  const std::size_t start = static_cast<std::size_t>(hash >> shard_bits_) & mask;
  for (std::size_t probe = 0; probe < shard.table.size(); ++probe) {
    Slot& slot = shard.table[(start + probe) & mask];
    const auto state = slot.state.load(std::memory_order_relaxed);
    if (state == Slot::State::Empty) return std::nullopt;
    if (state == Slot::State::Occupied && slot.key == ptr) {
      AllocationRecord record = slot.value;
      slot.state.store(Slot::State::Tombstone, std::memory_order_release);
      shard.size.fetch_sub(1, std::memory_order_relaxed);
      return record;
    }
  }
  return std::nullopt;
}

void MetadataStore::maybe_rehash(Shard& shard, std::size_t shard_bits) {
  if ((shard.used_slots + 1) * 10 <
      shard.table.size() * 6) return;
  const std::size_t live = shard.size.load(std::memory_order_relaxed);
  const std::size_t capacity = (live + 1) * 10 < shard.table.size() * 6
      ? shard.table.size() : shard.table.size() * 2;
  std::vector<Slot> old = std::move(shard.table);
  shard.table.assign(capacity, Slot{});
  shard.size.store(0, std::memory_order_relaxed);
  shard.used_slots = 0;
  for (const Slot& source : old) {
    if (source.state.load(std::memory_order_relaxed) != Slot::State::Occupied) continue;
    const std::uint64_t hash = hash_pointer(source.key);
    const std::size_t mask = shard.table.size() - 1;
    const std::size_t start = static_cast<std::size_t>(hash >> shard_bits) & mask;
    for (std::size_t probe = 0; probe < shard.table.size(); ++probe) {
      Slot& destination = shard.table[(start + probe) & mask];
      if (destination.state.load(std::memory_order_relaxed) == Slot::State::Empty) {
        destination.key = source.key;
        destination.value = source.value;
        destination.state.store(Slot::State::Occupied, std::memory_order_relaxed);
        shard.size.fetch_add(1, std::memory_order_relaxed);
        ++shard.used_slots;
        break;
      }
    }
  }
}

} // namespace fragmentx::runtime
