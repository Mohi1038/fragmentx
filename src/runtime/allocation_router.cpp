/// @file allocation_router.cpp
#include "allocation_router.hpp"
#include <algorithm>

namespace fragmentx {
namespace runtime {

void AllocationRouter::load_policy(const AllocationPolicy& policy) {
  auto snapshot = std::make_shared<RoutingPolicy>();
  snapshot->policy = policy;
  snapshot->arena_by_site.reserve(policy.arena_assignments.size());
  for (const auto& assignment : policy.arena_assignments)
    snapshot->arena_by_site.try_emplace(assignment.site_hash, assignment.arena_id);
  std::shared_ptr<const RoutingPolicy> immutable(std::move(snapshot));
  lifecycle_policy_snapshot_ = immutable;
  std::atomic_store_explicit(&policy_snapshot_, immutable, std::memory_order_release);
  policy_loaded_.store(true, std::memory_order_release);
}

void AllocationRouter::clear_policy() noexcept {
  lifecycle_policy_snapshot_.reset();
  std::atomic_store_explicit(&policy_snapshot_,
      std::shared_ptr<const RoutingPolicy>{}, std::memory_order_release);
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
  if (!policy_loaded_.load(std::memory_order_acquire))
    return route_default(size, alignment, hint);
  return route_policy(size, alignment, site_hash, hint);
}

RoutingDecision AllocationRouter::route_policy(
    std::size_t size, std::size_t alignment,
    uint64_t site_hash, LifetimeHint hint) const noexcept
{
  const auto snapshot = std::atomic_load_explicit(
      &policy_snapshot_, std::memory_order_acquire);
  return route_with_snapshot(size, alignment, site_hash, hint, snapshot);
}

RoutingDecision AllocationRouter::route_policy_lifecycle_locked(
    std::size_t size, std::size_t alignment,
    uint64_t site_hash, LifetimeHint hint) const noexcept
{
  const auto snapshot = lifecycle_policy_snapshot_;
  return route_with_snapshot(size, alignment, site_hash, hint, snapshot);
}

RoutingDecision AllocationRouter::route_with_snapshot(
    std::size_t size, std::size_t alignment, uint64_t site_hash,
    LifetimeHint hint,
    const std::shared_ptr<const RoutingPolicy>& snapshot) const noexcept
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

  // Policy-based routing (highest priority). The caller may already hold the
  // allocator lifecycle guard; the immutable shared_ptr still pins the
  // snapshot for this entire route and remains safe for direct router users.
  {
    if (!snapshot) return route_default(size, alignment, hint);
    {
      const auto assignment = snapshot->arena_by_site.find(site_hash);
      if (assignment != snapshot->arena_by_site.end()) {
        d.arena_id = assignment->second;
        for (const auto& arena : snapshot->policy.arenas) {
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
          if (d.arena_id == arena.id && !arena.config.size_classes.empty()) {
            const auto bucket = std::lower_bound(arena.config.size_classes.begin(),
                arena.config.size_classes.end(), size);
            if (bucket != arena.config.size_classes.end()) {
              d.size_class_idx = static_cast<uint32_t>(
                  bucket - arena.config.size_classes.begin());
              d.rounded_size = *bucket;
            }
          }
          break;
        }
      }
      for (const auto& override : snapshot->policy.size_class_overrides) {
        if (size >= override.min_size && size <= override.max_size) {
          d.arena_id = override.target_arena_id;
          d.rounded_size = override.target_class;
          d.size_class_idx = SizeClassManager::class_index(override.target_class);
          const auto target_arena = std::find_if(snapshot->policy.arenas.begin(),
              snapshot->policy.arenas.end(), [&](const PolicyArena& arena) {
                return arena.id == override.target_arena_id;
              });
          if (target_arena != snapshot->policy.arenas.end() &&
              !target_arena->config.size_classes.empty()) {
            const auto bucket = std::lower_bound(
                target_arena->config.size_classes.begin(),
                target_arena->config.size_classes.end(), override.target_class);
            if (bucket != target_arena->config.size_classes.end() &&
                *bucket == override.target_class)
              d.size_class_idx = static_cast<uint32_t>(
                  bucket - target_arena->config.size_classes.begin());
          }
          return d;
        }
      }
      if (assignment != snapshot->arena_by_site.end()) return d;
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

