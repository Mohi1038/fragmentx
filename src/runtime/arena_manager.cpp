/// @file arena_manager.cpp
#include "arena_manager.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>

namespace fragmentx {
namespace runtime {

// ─── Arena::allocate ─────────────────────────────────────────────────────────

void* Arena::allocate(std::size_t size, std::size_t alignment,
                      uint32_t requested_class_idx) noexcept {
  if (!region || !active) return nullptr;

  uint32_t class_idx = SizeClassManager::class_index(size);
  std::size_t rounded = class_idx < NUM_SIZE_CLASSES
      ? SIZE_CLASS_SIZES[class_idx] : size;
  if (!size_classes.empty() && requested_class_idx < size_classes.size() &&
      size <= size_classes[requested_class_idx]) {
    class_idx = requested_class_idx;
    rounded = size_classes[class_idx];
  }

  // Fast path: check per-arena free list.
  if (type != ArenaType::Region && class_idx < NUM_SIZE_CLASSES) {
    const std::size_t effective_alignment = alignment ? alignment : 16;
    if (void* recycled = free_lists.pop_aligned(class_idx, effective_alignment)) {
      alloc_count.fetch_add(1, std::memory_order_relaxed);
      bytes_requested.fetch_add(size, std::memory_order_relaxed);
      return recycled;
    }
  }

  // Slow path: bump pointer from region.
  std::lock_guard<std::mutex> lk(mutex);
  void* ptr = region->bump_alloc(rounded, alignment ? alignment : 16);
  if (ptr) {
    alloc_count.fetch_add(1, std::memory_order_relaxed);
    bytes_requested.fetch_add(size, std::memory_order_relaxed);
  }
  return ptr;
}

void Arena::deallocate(void* ptr, uint32_t class_idx) noexcept {
  if (!ptr) return;
  if (type == ArenaType::Region) return;
  if (class_idx < NUM_SIZE_CLASSES) {
    free_lists.push(class_idx, ptr);
    free_count.fetch_add(1, std::memory_order_relaxed);
  }
  // Large or unknown: leak within arena (region is reclaimed on destroy).
}

// ─── ArenaManager ────────────────────────────────────────────────────────────

ArenaManager::ArenaManager(RegionManager& regions, std::size_t default_region_size)
    : regions_(regions), default_region_size_(default_region_size) {}

uint32_t ArenaManager::create_arena(const ArenaConfig& config) {
  const std::size_t region_size =
      config.initial_size ? config.initial_size : default_region_size_;

  Region* reg = regions_.acquire(region_size,
      (config.type == ArenaType::LongLived) ? RegionType::Large : RegionType::Small);
  if (!reg) return UINT32_MAX;

  std::lock_guard<std::mutex> lk(mutex_);
  auto arena       = std::make_unique<Arena>();
  arena->id        = next_id_++;
  arena->type      = config.type;
  arena->region    = reg;
  arena->label     = std::string(config.label);
  arena->size_classes = config.size_classes;

  const uint32_t id = arena->id;
  Arena* arena_ptr = arena.get();
  arenas_.push_back(std::move(arena));
  arena_index_.emplace(id, arena_ptr);
  return id;
}

Arena* ArenaManager::get_arena(uint32_t id) noexcept {
  std::lock_guard<std::mutex> lk(mutex_);
  if (arenas_.size() <= 4) {
    for (const auto& arena : arenas_)
      if (arena->id == id && arena->active) return arena.get();
    return nullptr;
  }
  const auto indexed = arena_index_.find(id);
  if (indexed != arena_index_.end()) return indexed->second;
  const auto it = std::lower_bound(arenas_.begin(), arenas_.end(), id,
      [](const std::unique_ptr<Arena>& arena, uint32_t target) {
        return arena->id < target;
      });
  return it == arenas_.end() || (*it)->id != id || !(*it)->active
      ? nullptr : it->get();
}

void ArenaManager::destroy_arena(uint32_t id) {
  std::lock_guard<std::mutex> lk(mutex_);
  for (auto it = arenas_.begin(); it != arenas_.end(); ++it) {
    if ((*it)->id == id) {
      regions_.release((*it)->region);
      (*it)->active = false;
      arena_index_.erase(id);
      arenas_.erase(it);
      return;
    }
  }
}

uint32_t ArenaManager::count() const noexcept {
  std::lock_guard<std::mutex> lk(mutex_);
  return static_cast<uint32_t>(arenas_.size());
}

std::vector<ArenaDescriptor> ArenaManager::descriptors() const {
  std::lock_guard<std::mutex> lk(mutex_);
  std::vector<ArenaDescriptor> out;
  out.reserve(arenas_.size());
  for (auto& a : arenas_) {
    ArenaDescriptor d;
    d.id               = a->id;
    d.type             = a->type;
    d.reserved_bytes   = a->region ? a->region->size : 0;
    d.used_bytes       = a->region ? a->region->cursor : 0;
    d.total_allocations    = a->alloc_count.load(std::memory_order_relaxed);
    d.total_deallocations  = a->free_count.load(std::memory_order_relaxed);
    d.label            = a->label;
    out.push_back(d);
  }
  return out;
}

ArenaMemoryUsage ArenaManager::memory_usage() const noexcept {
  ArenaMemoryUsage usage;
  std::lock_guard<std::mutex> manager_lock(mutex_);
  usage.active_arenas = static_cast<uint32_t>(arenas_.size());
  for (const auto& arena : arenas_) {
    std::lock_guard<std::mutex> arena_lock(arena->mutex);
    if (arena->region) {
      usage.reserved_bytes += arena->region->size;
      usage.bump_cursor_bytes += arena->region->cursor;
    }
  }
  return usage;
}

} // namespace runtime
} // namespace fragmentx

