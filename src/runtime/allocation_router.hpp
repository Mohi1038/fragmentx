#pragma once
/// @file allocation_router.hpp
/// @brief Routes allocation requests to arenas based on the active policy.

#include <fragmentx/policy.hpp>
#include <fragmentx/lifetime.hpp>
#include "size_classes.hpp"
#include <memory>
#include <optional>
#include <cstdint>
#include <atomic>
#include <unordered_map>

namespace fragmentx {
namespace runtime {

/// @brief Result of a routing decision.
struct RoutingDecision {
  uint32_t arena_id        = 0;         ///< Target arena ID.
  uint32_t size_class_idx  = 0;         ///< Size class index.
  std::size_t rounded_size = 0;         ///< Size after rounding to class.
  bool     use_fallback    = false;     ///< True: skip FragmentX arenas, use system malloc.
};

/// @brief Routes allocations to arenas using the active policy.
///
/// Routing priority:
///  1. If active policy has a site assignment for site_hash → use that arena.
///  2. If LifetimeHint is LongLived → use the designated long-lived arena.
///  3. Otherwise → route by size class to the default arena.
///  4. If no arena can serve the request → fallback.
class AllocationRouter {
public:
  /// @brief Set the arena to use for each routing category.
  void set_default_arena(uint32_t id)    noexcept { default_arena_id_    = id; }
  void set_longlived_arena(uint32_t id)  noexcept { longlived_arena_id_  = id; }
  void set_fallback_arena(uint32_t id)   noexcept { fallback_arena_id_   = id; }

  /// @brief Load a new policy. Thread-safe (swaps atomically via shared_ptr).
  void load_policy(const AllocationPolicy& policy);

  /// @brief Clear the active policy, reverting to default routing.
  void clear_policy() noexcept;

  /// @return true if a policy is currently loaded.
  [[nodiscard]] bool has_policy() const noexcept;

  /// @brief Compute a routing decision for the given allocation request.
  [[nodiscard]] RoutingDecision route(
      std::size_t  size,
      std::size_t  alignment,
      uint64_t     site_hash,
      LifetimeHint hint) const noexcept;

  /// @brief Route after the caller has established policy state under its
  ///        lifecycle guard. Loads the immutable shared snapshot exactly once.
  [[nodiscard]] RoutingDecision route_policy(
      std::size_t size, std::size_t alignment, uint64_t site_hash,
      LifetimeHint hint) const noexcept;

  /// @brief Route while the allocator lifecycle shared lock protects policy
  ///        replacement. This avoids atomic shared_ptr load synchronization;
  ///        callers must hold that lock for the complete allocation operation.
  [[nodiscard]] RoutingDecision route_policy_lifecycle_locked(
      std::size_t size, std::size_t alignment, uint64_t site_hash,
      LifetimeHint hint) const noexcept;

  /// @brief Route using permanent defaults without reading mutable policy state.
  /// Safe for an operation that observed no policy at its start: its linearized
  /// allocation may use the default arena while a policy is being installed.
  [[nodiscard]] RoutingDecision route_default(
      std::size_t size, std::size_t alignment, LifetimeHint hint) const noexcept;

private:
  struct RoutingPolicy {
    AllocationPolicy policy;
    std::unordered_map<uint64_t, uint32_t> arena_by_site;
  };

  [[nodiscard]] RoutingDecision route_with_snapshot(
      std::size_t size, std::size_t alignment, uint64_t site_hash,
      LifetimeHint hint,
      const std::shared_ptr<const RoutingPolicy>& snapshot) const noexcept;

  uint32_t default_arena_id_   = 1;
  uint32_t longlived_arena_id_ = 2;
  uint32_t fallback_arena_id_  = 3;

  // The policy is immutable once loaded; swapped atomically as a whole.
  std::shared_ptr<const RoutingPolicy>             policy_snapshot_{};
  // Read only while the owning Allocator holds its lifecycle shared lock.
  // Standalone router callers continue to use atomic shared_ptr operations.
  std::shared_ptr<const RoutingPolicy> lifecycle_policy_snapshot_{};
  std::atomic<bool>                        policy_loaded_{false};
};

} // namespace runtime
} // namespace fragmentx

