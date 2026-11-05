/// @file allocation_router.cpp
#include "allocation_router.hpp"
#include <mutex>

namespace fragmentx {
namespace runtime {

void AllocationRouter::load_policy(const AllocationPolicy& policy) {
  auto p = std::make_shared<AllocationPolicy>(policy);
  std::lock_guard<std::mutex> lk(policy_mutex_);
  policy_ = std::move(p);
  policy_loaded_.store(true, std::memory_order_release);
}

void AllocationRouter::clear_policy() noexcept {
  std::lock_guard<std::mutex> lk(policy_mutex_);
  policy_.reset();
  policy_loaded_.store(false, std::memory_order_release);
}

bool AllocationRouter::has_policy() const noexcept {
  return policy_loaded_.load(std::memory_order_acquire);
}

RoutingDecision AllocationRouter::route_default(
    std::size_t size, std::size_t alignment, LifetimeHint hint) const noexcept {
  (void)alignment;
  RoutingDecision d;
  d.size_class_idx = SizeClassManager::class_index(size);
  d.rounded_size = d.size_class_idx < NUM_SIZE_CLASSES
      ? SIZE_CLASS_SIZES[d.size_class_idx] : size;
  if (size > 32ULL * 1024 * 1024) {
    d.use_fallback = true;
    d.arena_id = fallback_arena_id_;
  } else {
    d.arena_id = hint == LifetimeHint::LongLived
        ? longlived_arena_id_ : default_arena_id_;
  }
  return d;
}

RoutingDecision AllocationRouter::route(
    std::size_t size, std::size_t alignment,
    uint64_t site_hash, LifetimeHint hint) const noexcept
{
  (void)alignment;
  RoutingDecision d;
  d.size_class_idx = SizeClassManager::class_index(size);
  d.rounded_size   = (d.size_class_idx < NUM_SIZE_CLASSES)
                       ? SIZE_CLASS_SIZES[d.size_class_idx]
                       : size;

  // Very large allocations: bypass arenas, use fallback.
  if (size > 32ULL * 1024 * 1024) {
    d.use_fallback = true;
    d.arena_id     = fallback_arena_id_;
    return d;
  }

  // Policy-based routing (highest priority).
  if (policy_loaded_.load(std::memory_order_acquire)) {
    std::lock_guard<std::mutex> lk(policy_mutex_);
    if (policy_) {
      auto opt = policy_->arena_for_site(site_hash);
      if (opt.has_value()) {
        d.arena_id = *opt;
        for (const auto& arena : policy_->arenas) {
          if (arena.id != d.arena_id) continue;
          if (arena.config.type == ArenaType::FixedPool &&
              arena.config.object_size >= size && arena.config.object_size > 0) {
            d.size_class_idx = SizeClassManager::class_index(arena.config.object_size);
            d.rounded_size = d.size_class_idx < NUM_SIZE_CLASSES
                ? SIZE_CLASS_SIZES[d.size_class_idx] : arena.config.object_size;
          } else if (arena.config.type == ArenaType::FixedPool &&
                     arena.config.object_size < size) {
            d.arena_id = default_arena_id_;
          }
          break;
        }
      }
      for (const auto& override : policy_->size_class_overrides) {
        if (size >= override.min_size && size <= override.max_size) {
          d.arena_id = override.target_arena_id;
          d.rounded_size = override.target_class;
          d.size_class_idx = SizeClassManager::class_index(override.target_class);
          return d;
        }
      }
      if (opt.has_value()) return d;
    }
  }

  // Lifetime-hint routing.
  if (hint == LifetimeHint::LongLived) {
    d.arena_id = longlived_arena_id_;
    return d;
  }

  // Default: route by size class to default arena.
  d.arena_id = default_arena_id_;
  return d;
}

} // namespace runtime
} // namespace fragmentx

