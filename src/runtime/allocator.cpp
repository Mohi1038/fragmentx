/// @file allocator.cpp
/// @brief fragmentx::Allocator — the top-level allocator tying all components together.

#include <fragmentx/allocator.hpp>
#include <fragmentx/policy.hpp>
#include <fragmentx/capture.hpp>
#include "region_manager.hpp"
#include "arena_manager.hpp"
#include "allocation_router.hpp"
#include "metadata_store.hpp"
#include "thread_cache.hpp"
#include "size_classes.hpp"

#include <cstdlib>
#include <cstring>
#include <atomic>
#include <algorithm>
#include <array>
#include <vector>
#include <mutex>
#include <shared_mutex>
#if defined(_MSC_VER)
#  include <intrin.h>
#  include <malloc.h>
#endif
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
#  include <unistd.h>
#endif

#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
#  include <sys/mman.h>
#endif

// AddressSanitizer annotations (no-ops when not building with ASan).
#if defined(__has_feature)
#  if __has_feature(address_sanitizer)
#    define FRAGMENTX_HAVE_ASAN 1
#    include <sanitizer/asan_interface.h>
#    define FX_POISON(ptr, sz)   ASAN_POISON_MEMORY_REGION(ptr, sz)
#    define FX_UNPOISON(ptr, sz) ASAN_UNPOISON_MEMORY_REGION(ptr, sz)
#  endif
#endif
#ifndef FX_POISON
#  define FX_POISON(ptr, sz)   (void)(ptr); (void)(sz)
#  define FX_UNPOISON(ptr, sz) (void)(ptr); (void)(sz)
#endif

namespace fragmentx {

namespace {
constexpr std::size_t COUNTER_SHARD_COUNT = 64;
std::atomic<uint64_t> next_allocator_instance{1};

std::size_t current_counter_shard() noexcept {
  static std::atomic<std::size_t> next{0};
  thread_local const std::size_t index =
      next.fetch_add(1, std::memory_order_relaxed) % COUNTER_SHARD_COUNT;
  return index;
}
} // namespace

// ─── Impl ────────────────────────────────────────────────────────────────────

struct Allocator::Impl {
  Config                       config;
  runtime::RegionManager       regions;
  runtime::ArenaManager        arenas;
  runtime::AllocationRouter    router;
  runtime::MetadataStore       metadata;
  mutable std::shared_mutex    lifecycle_mutex;

  // Arena IDs (created during init).
  uint32_t default_arena_id   = 0;
  uint32_t longlived_arena_id = 0;
  uint32_t fallback_arena_id  = 0;  // Not a real FragmentX arena; marker only.
  runtime::Arena* default_arena = nullptr;
  runtime::Arena* longlived_arena = nullptr;

  // The registry owns cache objects. A thread-local lease identifies the
  // cache it uses and retires it on thread exit. The registry mutex serializes
  // retirement against policy replacement and allocator destruction.
  struct CacheRegistry {
    std::mutex mutex;
    Impl* owner = nullptr;
    std::vector<runtime::ThreadCache*> caches;
  };
  struct CacheLease {
    uint64_t instance_id = 0;
    std::weak_ptr<CacheRegistry> registry;
    runtime::ThreadCache* cache = nullptr;
  };
  struct ThreadCacheLeases {
    std::vector<CacheLease> entries;
    uint64_t last_instance_id = 0;
    runtime::ThreadCache* last_cache = nullptr;
    ~ThreadCacheLeases() {
      for (auto& entry : entries) {
        if (auto registry = entry.registry.lock()) {
          std::lock_guard<std::mutex> lock(registry->mutex);
          if (registry->owner && entry.cache)
            registry->owner->release_thread_cache_locked(entry.cache);
        }
      }
    }
  };
  static thread_local ThreadCacheLeases tl_caches;
  const uint64_t instance_id = next_allocator_instance.fetch_add(1, std::memory_order_relaxed);
  std::shared_ptr<CacheRegistry> cache_registry = std::make_shared<CacheRegistry>();
  std::vector<uint32_t> active_policy_arenas;
  std::vector<uint32_t> retired_policy_arenas;
  std::atomic<bool> has_retired_arenas{false};

  // Cache-line-separated counters avoid one shared atomic cache line on every
  // allocation. A thread uses one stable shard for the lifetime of the process.
  struct alignas(128) CounterShard {
    std::atomic<uint64_t> allocations{0};
    std::atomic<uint64_t> frees{0};
    std::atomic<uint64_t> reallocations{0};
    std::atomic<uint64_t> requested_bytes{0};
    std::atomic<uint64_t> fallback_allocations{0};
    std::atomic<uint64_t> policy_routed_allocations{0};
    std::atomic<uint64_t> cache_hits{0};
    std::atomic<uint64_t> cache_misses{0};
    std::atomic<uint64_t> live_requested_bytes{0};
    std::atomic<uint64_t> live_reserved_bytes{0};
  };
  static_assert(sizeof(CounterShard) == 128);
  std::array<CounterShard, COUNTER_SHARD_COUNT> counter_shards{};

  CounterShard& counters_for_current_thread() noexcept {
    return counter_shards[current_counter_shard()];
  }

  runtime::Arena* get_arena(uint32_t id) noexcept {
    if (id == default_arena_id) return default_arena;
    if (id == longlived_arena_id) return longlived_arena;
    return arenas.get_arena(id);
  }

  bool is_active_policy_arena(uint32_t id) const noexcept {
    return std::find(active_policy_arenas.begin(), active_policy_arenas.end(), id) !=
        active_policy_arenas.end();
  }

  void flush_policy_cache(runtime::ThreadCache& owner,
                          runtime::ThreadCache::PolicyArena& cache) noexcept {
    if (cache.arena_id == UINT32_MAX) return;
    runtime::Arena* arena = get_arena(cache.arena_id);
    std::size_t flushed = 0;
    uint64_t flushed_bytes = 0;
    for (const auto& pc : cache.per_class)
      for (std::size_t i = 0; i < pc.count; ++i)
        { ++flushed; flushed_bytes += pc.allocated_sizes[i]; }
    if (arena) {
      for (std::size_t class_idx = 0;
           class_idx < cache.per_class.size(); ++class_idx) {
        auto& pc = cache.per_class[class_idx];
        for (std::size_t i = 0; i < pc.count; ++i) {
          FX_UNPOISON(pc.slots[i], pc.allocated_sizes[i]);
          arena->deallocate(pc.slots[i], static_cast<uint32_t>(class_idx));
        }
        pc.count = 0;
      }
      if (flushed)
        arena->cached_blocks.fetch_sub(flushed, std::memory_order_release);
    }
    owner.cached_blocks.fetch_sub(flushed, std::memory_order_relaxed);
    owner.cached_payload_bytes.fetch_sub(flushed_bytes, std::memory_order_relaxed);
    for (auto& pc : cache.per_class) pc.count = 0;
    cache.arena_id = UINT32_MAX;
  }

  void flush_policy_caches_locked() noexcept {
    // Policy cache fields are only touched while holding lifecycle_mutex in
    // shared mode. Default-cache operations may continue concurrently, but use
    // disjoint fields in each ThreadCache.
    std::lock_guard<std::mutex> registry_lock(cache_registry->mutex);
    for (auto* cache : cache_registry->caches)
      for (auto& policy_cache : cache->policy_arenas)
        flush_policy_cache(*cache, policy_cache);
  }

  void flush_default_cache(runtime::ThreadCache& cache) noexcept {
    runtime::Arena* arena = get_arena(default_arena_id);
    uint64_t blocks = 0;
    uint64_t bytes = 0;
    for (std::size_t class_idx = 0; class_idx < cache.per_class.size(); ++class_idx) {
      auto& pc = cache.per_class[class_idx];
      const std::size_t class_size = runtime::SIZE_CLASS_SIZES[class_idx];
      for (std::size_t i = 0; i < pc.count; ++i) {
        FX_UNPOISON(pc.slots[i], class_size);
        if (arena) arena->deallocate(pc.slots[i], static_cast<uint32_t>(class_idx));
      }
      blocks += pc.count;
      bytes += pc.count * class_size;
      pc.count = 0;
    }
    cache.cached_blocks.fetch_sub(blocks, std::memory_order_relaxed);
    cache.cached_payload_bytes.fetch_sub(bytes, std::memory_order_relaxed);
  }

  void release_thread_cache_locked(runtime::ThreadCache* cache) noexcept {
    if (!cache) return;
    flush_default_cache(*cache);
    for (auto& policy_cache : cache->policy_arenas)
      flush_policy_cache(*cache, policy_cache);
    auto it = std::find(cache_registry->caches.begin(),
                        cache_registry->caches.end(), cache);
    if (it != cache_registry->caches.end()) cache_registry->caches.erase(it);
    delete cache;
  }

  void count_allocation(std::size_t size, std::size_t reserved) noexcept {
    auto& counters = counters_for_current_thread();
    counters.allocations.fetch_add(1, std::memory_order_relaxed);
    counters.requested_bytes.fetch_add(size, std::memory_order_relaxed);
    counters.live_requested_bytes.fetch_add(size, std::memory_order_relaxed);
    counters.live_reserved_bytes.fetch_add(reserved, std::memory_order_relaxed);
  }
  void count_free(std::size_t size, std::size_t reserved) noexcept {
    auto& counters = counters_for_current_thread();
    counters.frees.fetch_add(1, std::memory_order_relaxed);
    counters.live_requested_bytes.fetch_sub(size, std::memory_order_relaxed);
    counters.live_reserved_bytes.fetch_sub(reserved, std::memory_order_relaxed);
  }
  void count_reallocation(std::size_t old_size = 0, std::size_t new_size = 0) noexcept {
    auto& counters = counters_for_current_thread();
    counters.reallocations.fetch_add(1, std::memory_order_relaxed);
    if (new_size > old_size)
      counters.live_requested_bytes.fetch_add(new_size - old_size, std::memory_order_relaxed);
    else if (old_size > new_size)
      counters.live_requested_bytes.fetch_sub(old_size - new_size, std::memory_order_relaxed);
  }
  void count_fallback() noexcept {
    counters_for_current_thread().fallback_allocations.fetch_add(1, std::memory_order_relaxed);
  }
  void count_policy_route() noexcept {
    counters_for_current_thread().policy_routed_allocations.fetch_add(1,
        std::memory_order_relaxed);
  }
  void count_cache_hit() noexcept {
    counters_for_current_thread().cache_hits.fetch_add(1, std::memory_order_relaxed);
  }
  void count_cache_miss() noexcept {
    counters_for_current_thread().cache_misses.fetch_add(1, std::memory_order_relaxed);
  }

  void* allocate_fallback(std::size_t size, std::size_t alignment) noexcept {
    const std::size_t ps = runtime::RegionManager::page_size();
    const std::size_t effective = std::max(alignment, alignof(std::max_align_t));
    (void)effective;
    const std::size_t aligned_size = (size + ps - 1) & ~(ps - 1);
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
    void* ptr = ::mmap(nullptr, aligned_size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ptr == MAP_FAILED) return nullptr;
    return ptr;
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
    return ::VirtualAlloc(nullptr, aligned_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#else
    const std::size_t rounded = (size + effective - 1) & ~(effective - 1);
    return std::aligned_alloc(effective, rounded);
#endif
  }

  void reclaim_retired_locked() {
    auto it = retired_policy_arenas.begin();
    while (it != retired_policy_arenas.end()) {
      runtime::Arena* arena = arenas.get_arena(*it);
      if (!arena || (arena->live_allocations.load(std::memory_order_acquire) == 0 &&
                     arena->cached_blocks.load(std::memory_order_acquire) == 0)) {
        arenas.destroy_arena(*it);
        it = retired_policy_arenas.erase(it);
      } else {
        ++it;
      }
    }
    has_retired_arenas.store(!retired_policy_arenas.empty(), std::memory_order_release);
  }

  void reclaim_retired() {
    if (!has_retired_arenas.load(std::memory_order_acquire)) return;
    std::unique_lock lock(lifecycle_mutex);
    reclaim_retired_locked();
  }

  bool install_policy(const AllocationPolicy& input) {
    std::unique_lock lifecycle_lock(lifecycle_mutex);
    if (!input.is_valid()) return false;
    std::unordered_map<uint32_t, uint32_t> remap;
    for (const auto& definition : input.arenas) {
      if (definition.id == 0 || remap.contains(definition.id) ||
          definition.config.type == ArenaType::Fallback) return false;
      const auto& classes = definition.config.size_classes;
      if (!classes.empty()) {
        if (definition.config.type == ArenaType::FixedPool ||
            classes.size() > runtime::NUM_SIZE_CLASSES ||
            classes.back() != runtime::LARGE_ALLOC_THRESHOLD) return false;
        std::size_t previous = 0;
        for (const std::size_t size_class : classes) {
          if (size_class <= previous ||
              size_class > runtime::LARGE_ALLOC_THRESHOLD) return false;
          previous = size_class;
        }
      }
      remap.emplace(definition.id, 0);
    }
    std::size_t reclaimable = 0;
    for (uint32_t id : active_policy_arenas)
      if (runtime::Arena* arena = arenas.get_arena(id);
          !arena || arena->live_allocations.load(std::memory_order_acquire) == 0)
        ++reclaimable;
    const std::size_t retained_count = arenas.count() - reclaimable;
    if (retained_count + input.arenas.size() > config.max_arenas) return false;
    for (const auto& assignment : input.arena_assignments)
      if (!remap.contains(assignment.arena_id)) return false;
    for (const auto& override : input.size_class_overrides) {
      const auto target = std::find_if(input.arenas.begin(), input.arenas.end(),
          [&](const PolicyArena& definition) {
            return definition.id == override.target_arena_id;
          });
      const bool custom_target_class = target != input.arenas.end() &&
          !target->config.size_classes.empty() &&
          std::binary_search(target->config.size_classes.begin(),
                             target->config.size_classes.end(),
                             override.target_class);
      const bool default_target_class = target != input.arenas.end() &&
          target->config.size_classes.empty() &&
          override.target_class <= runtime::LARGE_ALLOC_THRESHOLD &&
          runtime::SizeClassManager::round_up(override.target_class) ==
              override.target_class;
      const bool large_target_class = target != input.arenas.end() &&
          override.target_class > runtime::LARGE_ALLOC_THRESHOLD;
      if (!remap.contains(override.target_arena_id) ||
          override.min_size > override.max_size ||
          override.target_class < override.max_size ||
          override.target_class == 0 ||
          (!custom_target_class && !default_target_class &&
           !large_target_class)) return false;
    }
    // Cache blocks belong to the currently active arenas. Drain them before
    // checking the arena budget or moving those arenas to retirement.
    flush_policy_caches_locked();
    reclaim_retired_locked();
    remap.clear();
    for (const auto& definition : input.arenas) {
      ArenaConfig arena_config = definition.config;
      if (arena_config.label.empty()) arena_config.label = definition.rationale;
      const uint32_t runtime_id = arenas.create_arena(arena_config);
      if (runtime_id == UINT32_MAX) {
        for (const auto& [policy_id, created_id] : remap) {
          (void)policy_id;
          arenas.destroy_arena(created_id);
        }
        return false;
      }
      remap.emplace(definition.id, runtime_id);
    }
    AllocationPolicy executable = input;
    for (auto& definition : executable.arenas)
      definition.id = remap.at(definition.id);
    for (auto& assignment : executable.arena_assignments) {
      const auto it = remap.find(assignment.arena_id);
      if (it == remap.end()) return false;
      assignment.arena_id = it->second;
    }
    for (auto& override : executable.size_class_overrides) {
      const auto it = remap.find(override.target_arena_id);
      if (it == remap.end()) return false;
      override.target_arena_id = it->second;
    }
    retired_policy_arenas.insert(retired_policy_arenas.end(),
        active_policy_arenas.begin(), active_policy_arenas.end());
    has_retired_arenas.store(!retired_policy_arenas.empty(), std::memory_order_release);
    active_policy_arenas.clear();
    for (const auto& definition : executable.arenas)
      active_policy_arenas.push_back(definition.id);
    router.load_policy(executable);
    active_policy_name = input.name;
    reclaim_retired_locked();
    return true;
  }

  void clear_policy() {
    std::unique_lock lifecycle_lock(lifecycle_mutex);
    flush_policy_caches_locked();
    router.clear_policy();
    retired_policy_arenas.insert(retired_policy_arenas.end(),
        active_policy_arenas.begin(), active_policy_arenas.end());
    has_retired_arenas.store(!retired_policy_arenas.empty(), std::memory_order_release);
    active_policy_arenas.clear();
    active_policy_name.clear();
    reclaim_retired_locked();
  }

  std::string active_policy_name;

  explicit Impl(const Config& cfg)
      : config(cfg)
      , arenas(regions, cfg.region_size)
  {
    cache_registry->owner = this;
    // Create the default arenas.
    ArenaConfig gen_cfg;
    gen_cfg.type         = ArenaType::GeneralPurpose;
    gen_cfg.initial_size = cfg.region_size;
    gen_cfg.label        = "default";
    default_arena_id     = arenas.create_arena(gen_cfg);
    default_arena        = arenas.get_arena(default_arena_id);

    ArenaConfig ll_cfg;
    ll_cfg.type          = ArenaType::LongLived;
    ll_cfg.initial_size  = cfg.region_size / 2;
    ll_cfg.label         = "longlived";
    longlived_arena_id   = arenas.create_arena(ll_cfg);
    longlived_arena      = arenas.get_arena(longlived_arena_id);

    router.set_default_arena(default_arena_id);
    router.set_longlived_arena(longlived_arena_id);

    // Load policy if specified.
    if (!cfg.policy_path.empty()) {
      auto opt = PolicyLoader::load(cfg.policy_path);
      if (opt) {
        (void)install_policy(*opt);
      }
    }
  }

  ~Impl() {
    std::lock_guard<std::mutex> lock(cache_registry->mutex);
    cache_registry->owner = nullptr;
    for (auto* cache : cache_registry->caches) {
      flush_default_cache(*cache);
      for (auto& policy_cache : cache->policy_arenas)
        flush_policy_cache(*cache, policy_cache);
      delete cache;
    }
    cache_registry->caches.clear();
  }

  runtime::ThreadCache* get_thread_cache() {
    if (tl_caches.last_instance_id == instance_id && tl_caches.last_cache)
      return tl_caches.last_cache;
    for (auto it = tl_caches.entries.begin(); it != tl_caches.entries.end();) {
      if (it->registry.expired()) {
        it = tl_caches.entries.erase(it);
        continue;
      }
      if (it->instance_id == instance_id) {
        tl_caches.last_instance_id = instance_id;
        tl_caches.last_cache = it->cache;
        return it->cache;
      }
      ++it;
    }
    auto* cache = new runtime::ThreadCache{};
    {
      std::lock_guard<std::mutex> lock(cache_registry->mutex);
      cache_registry->caches.push_back(cache);
    }
    tl_caches.entries.push_back({instance_id, cache_registry, cache});
    tl_caches.last_instance_id = instance_id;
    tl_caches.last_cache = cache;
    return cache;
  }

  [[nodiscard]] void* do_allocate(std::size_t size, std::size_t alignment,
                                   LifetimeHint hint, uint64_t recorded_site = 0) noexcept
  {
    // Permanent default arenas are never reclaimed. Keep policy installation
    // out of their hot path while preserving the shared lock for policy-owned
    // arenas, whose lifetime is tied to outstanding allocations.
    bool policy_active = router.has_policy();
    const bool permanent_default_path = !policy_active &&
        !has_retired_arenas.load(std::memory_order_acquire);
    std::shared_lock<std::shared_mutex> lifecycle_lock(lifecycle_mutex,
        std::defer_lock);
    if (!permanent_default_path) lifecycle_lock.lock();
    if (lifecycle_lock.owns_lock()) policy_active = router.has_policy();
    if (size == 0) size = 1; // Guarantee unique non-null pointer.
    if (alignment == 0) alignment = config.default_alignment;
    if ((alignment & (alignment - 1)) != 0) return nullptr;

#if defined(_MSC_VER)
    const void* return_address = _ReturnAddress();
#elif defined(__GNUC__) || defined(__clang__)
    const void* return_address = __builtin_return_address(0);
#else
    const void* return_address = nullptr;
#endif
    const uint64_t site_hash = recorded_site ? recorded_site
                                             : site_hash_from_address(return_address);

    const auto decision = policy_active
        ? router.route_policy_lifecycle_locked(size, alignment, site_hash, hint)
        : router.route_default(size, alignment, hint);

    // Try thread-local cache first (small allocations only).
    if (!decision.use_fallback && !policy_active
        && decision.arena_id == default_arena_id
        && alignment == config.default_alignment
        && decision.size_class_idx < runtime::NUM_SIZE_CLASSES)
    {
      auto* cache = get_thread_cache();
      void* cached = cache->per_class[decision.size_class_idx].pop();
      if (cached) {
        cache->cached_blocks.fetch_sub(1, std::memory_order_relaxed);
        cache->cached_payload_bytes.fetch_sub(decision.rounded_size,
                                               std::memory_order_relaxed);
        FX_UNPOISON(cached, decision.rounded_size);
        count_cache_hit();
        count_allocation(size, decision.rounded_size);
        if (policy_active && decision.arena_id != default_arena_id)
          count_policy_route();
        // Store metadata.
        runtime::AllocationRecord rec{};
        rec.ptr              = cached;
        rec.requested_size   = size;
        rec.allocated_size   = decision.rounded_size;
        rec.arena_id         = decision.arena_id;
        rec.size_class_index = decision.size_class_idx;
        rec.alignment        = alignment ? alignment : config.default_alignment;
        metadata.insert(cached, rec);
        if (runtime::Arena* owner = get_arena(decision.arena_id))
          owner->live_allocations.fetch_add(1, std::memory_order_relaxed);
        return cached;
      }
      count_cache_miss();
    }

    // Policy-owned blocks use a small direct-mapped TLS cache keyed by arena
    // and class. The lifecycle shared lock held above prevents replacement or
    // reclamation while a cache slot is inspected or changed.
    if (!decision.use_fallback && policy_active &&
        alignment == config.default_alignment &&
        decision.size_class_idx < runtime::NUM_SIZE_CLASSES) {
      auto* cache = get_thread_cache();
      auto& arena_cache = cache->policy_arenas[
          decision.arena_id % runtime::ThreadCache::POLICY_ARENA_SLOTS];
      if (arena_cache.arena_id != decision.arena_id) {
        flush_policy_cache(*cache, arena_cache);
        arena_cache.arena_id = decision.arena_id;
      }
      auto& pc = arena_cache.per_class[decision.size_class_idx];
      if (pc.count) {
        runtime::Arena* owner = get_arena(decision.arena_id);
        if (owner) {
          void* cached = pc.slots[--pc.count];
          const std::size_t cached_size = pc.allocated_sizes[pc.count];
          cache->cached_blocks.fetch_sub(1, std::memory_order_relaxed);
          cache->cached_payload_bytes.fetch_sub(cached_size,
                                                 std::memory_order_relaxed);
          owner->cached_blocks.fetch_sub(1, std::memory_order_relaxed);
          owner->live_allocations.fetch_add(1, std::memory_order_relaxed);
          FX_UNPOISON(cached, cached_size);
          count_cache_hit();
          count_allocation(size, decision.rounded_size);
          if (decision.arena_id != default_arena_id)
            count_policy_route();
          runtime::AllocationRecord rec{};
          rec.ptr = cached;
          rec.requested_size = size;
          rec.allocated_size = decision.rounded_size;
          rec.arena_id = decision.arena_id;
          rec.size_class_index = decision.size_class_idx;
          rec.alignment = alignment;
          metadata.insert(cached, rec);
          return cached;
        }
      }
      count_cache_miss();
    }

    // Fall back to system allocator for very large requests or when flagged.
    if (decision.use_fallback || config.fallback_to_system) {
      if (decision.use_fallback) {
        void* ptr = allocate_fallback(size, alignment);
        if (ptr) {
          count_allocation(size, size);
          count_fallback();
          runtime::AllocationRecord rec{};
          rec.ptr = ptr; rec.requested_size = size; rec.allocated_size = size;
          rec.arena_id = UINT32_MAX; // Sentinel: system-allocated.
          metadata.insert(ptr, rec);
        }
        return ptr;
      }
    }

    // Serve from arena.
    runtime::Arena* arena = get_arena(decision.arena_id);
    if (!arena) arena = get_arena(default_arena_id);
    if (!arena) return nullptr;

    const std::size_t eff_align = alignment;
    void* ptr = arena->allocate(decision.rounded_size, eff_align,
                                decision.size_class_idx);
    bool system_fallback = false;

    if (!ptr && config.fallback_to_system) {
      // Arena exhausted; use system malloc.
      ptr = allocate_fallback(size, eff_align);
      if (!ptr) return nullptr;
      count_fallback();
      system_fallback = true;
    }

    if (ptr) {
      const std::size_t actual_size = system_fallback ? size : decision.rounded_size;
      FX_UNPOISON(ptr, actual_size);
      count_allocation(size, actual_size);
      if (policy_active && !system_fallback &&
          decision.arena_id != default_arena_id)
        count_policy_route();
      runtime::AllocationRecord rec{};
      rec.ptr              = ptr;
      rec.requested_size   = size;
      rec.allocated_size   = actual_size;
      rec.arena_id         = system_fallback ? UINT32_MAX : decision.arena_id;
      rec.size_class_index = system_fallback ? runtime::NUM_SIZE_CLASSES : decision.size_class_idx;
      rec.alignment        = eff_align;
      metadata.insert(ptr, rec);
      if (!system_fallback)
        arena->live_allocations.fetch_add(1, std::memory_order_relaxed);
    }
    return ptr;
  }

  bool deallocate_if_owned(void* ptr) noexcept {
    if (!ptr) return false;
    const auto rec = metadata.take(ptr);
    if (!rec) return false;
    const uint32_t arena_id = rec->arena_id;
    const bool needs_lifecycle = arena_id != UINT32_MAX &&
        arena_id != default_arena_id && arena_id != longlived_arena_id;
    {
      // A taken policy-owned allocation still has live_allocations > 0, so a
      // concurrent policy replacement retains its arena until this protected
      // deallocation has returned the block and decremented that count.
      std::shared_lock<std::shared_mutex> lifecycle_lock(lifecycle_mutex,
          std::defer_lock);
      if (needs_lifecycle) lifecycle_lock.lock();
      const uint32_t class_idx = rec->size_class_index;
      const std::size_t alloc_sz = rec->allocated_size;
      count_free(rec->requested_size, alloc_sz);
      if (arena_id == UINT32_MAX) {
        const std::size_t ps = runtime::RegionManager::page_size();
        const std::size_t aligned_size = (alloc_sz + ps - 1) & ~(ps - 1);
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
        ::munmap(ptr, aligned_size);
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
        ::VirtualFree(ptr, 0, MEM_RELEASE);
#else
        std::free(ptr);
#endif
      } else if (class_idx < runtime::NUM_SIZE_CLASSES &&
                 arena_id == default_arena_id && !router.has_policy() &&
                 rec->alignment == config.default_alignment) {
        auto* cache = get_thread_cache();
        auto& pc = cache->per_class[class_idx];
        if (!pc.full()) {
          FX_POISON(ptr, alloc_sz);
          pc.push(ptr);
          cache->cached_blocks.fetch_add(1, std::memory_order_relaxed);
          cache->cached_payload_bytes.fetch_add(
              runtime::SIZE_CLASS_SIZES[class_idx], std::memory_order_relaxed);
        } else {
          runtime::Arena* arena = get_arena(arena_id);
          if (arena) {
            for (std::size_t i = 0; i < pc.count / 2; ++i) {
              FX_UNPOISON(pc.slots[i], runtime::SIZE_CLASS_SIZES[class_idx]);
              arena->deallocate(pc.slots[i], class_idx);
            }
            const std::size_t flushed = pc.count / 2;
            cache->cached_blocks.fetch_sub(flushed, std::memory_order_relaxed);
            cache->cached_payload_bytes.fetch_sub(
                flushed * runtime::SIZE_CLASS_SIZES[class_idx],
                std::memory_order_relaxed);
            const std::size_t remaining = pc.count - pc.count / 2;
            std::memmove(pc.slots.data(), pc.slots.data() + pc.count / 2,
                         remaining * sizeof(void*));
            pc.count = remaining;
          }
          FX_POISON(ptr, alloc_sz);
          pc.push(ptr);
        }
      } else {
        runtime::Arena* arena = get_arena(arena_id);
        if (arena) {
          const bool active_policy_owner = needs_lifecycle &&
              is_active_policy_arena(arena_id);
          if (active_policy_owner && arena->type != ArenaType::Region &&
              class_idx < runtime::NUM_SIZE_CLASSES &&
              rec->alignment == config.default_alignment) {
            auto* cache = get_thread_cache();
            auto& arena_cache = cache->policy_arenas[
                arena_id % runtime::ThreadCache::POLICY_ARENA_SLOTS];
            if (arena_cache.arena_id != arena_id) {
              flush_policy_cache(*cache, arena_cache);
              arena_cache.arena_id = arena_id;
            }
            auto& pc = arena_cache.per_class[class_idx];
            if (pc.count == pc.slots.size()) {
              for (std::size_t i = 0; i < pc.count; ++i) {
                FX_UNPOISON(pc.slots[i], pc.allocated_sizes[i]);
                arena->deallocate(pc.slots[i], class_idx);
              }
              arena->cached_blocks.fetch_sub(pc.count, std::memory_order_relaxed);
              uint64_t flushed_bytes = 0;
              for (std::size_t i = 0; i < pc.count; ++i)
                flushed_bytes += pc.allocated_sizes[i];
              cache->cached_blocks.fetch_sub(pc.count, std::memory_order_relaxed);
              cache->cached_payload_bytes.fetch_sub(
                  flushed_bytes, std::memory_order_relaxed);
              pc.count = 0;
            }
            FX_POISON(ptr, alloc_sz);
            pc.slots[pc.count] = ptr;
            pc.allocated_sizes[pc.count] = alloc_sz;
            ++pc.count;
            cache->cached_blocks.fetch_add(1, std::memory_order_relaxed);
            cache->cached_payload_bytes.fetch_add(alloc_sz,
                                                  std::memory_order_relaxed);
            arena->cached_blocks.fetch_add(1, std::memory_order_relaxed);
            arena->live_allocations.fetch_sub(1, std::memory_order_release);
            // Cached policy frees are counted above; the arena remains alive
            // through cached_blocks until reuse or replacement drains the slot.
          } else {
            if (arena->type == ArenaType::Region) {
              FX_POISON(ptr, alloc_sz);
            } else {
              FX_UNPOISON(ptr, alloc_sz);
            }
            // Do not put differently aligned blocks into a class list that
            // could later serve an incompatible alignment request. Such
            // blocks are reclaimed with the region instead.
            arena->deallocate(ptr, rec->alignment != config.default_alignment
                ? UINT32_MAX : class_idx);
            arena->live_allocations.fetch_sub(1, std::memory_order_release);
          }
        } else {
          FX_POISON(ptr, alloc_sz);
          const std::size_t ps = runtime::RegionManager::page_size();
          const std::size_t aligned_size = (alloc_sz + ps - 1) & ~(ps - 1);
#if defined(FRAGMENTX_PLATFORM_LINUX) || defined(FRAGMENTX_PLATFORM_MACOS)
          ::munmap(ptr, aligned_size);
#elif defined(FRAGMENTX_PLATFORM_WINDOWS)
          ::VirtualFree(ptr, 0, MEM_RELEASE);
#else
          std::free(ptr);
#endif
        }
      }
    }
    if (needs_lifecycle) reclaim_retired();
    return true;
  }

  void deallocate(void* ptr) noexcept {
    if (!ptr) return;
    if (!deallocate_if_owned(ptr)) {
      std::free(ptr);
    }
  }
};

thread_local Allocator::Impl::ThreadCacheLeases Allocator::Impl::tl_caches{};

// ─── Allocator public API ────────────────────────────────────────────────────

Allocator::Allocator(const Config& config)
    : impl_(std::make_unique<Impl>(config))
{}

Allocator::~Allocator() = default;
Allocator::Allocator(Allocator&&) noexcept = default;
Allocator& Allocator::operator=(Allocator&&) noexcept = default;

void* Allocator::allocate(std::size_t size, std::size_t alignment) noexcept {
  return impl_->do_allocate(size, alignment, LifetimeHint::Unknown);
}

void* Allocator::allocate_at_site(std::size_t size, uint64_t site_hash,
                                  std::size_t alignment) noexcept {
  return impl_->do_allocate(size, alignment, LifetimeHint::Unknown, site_hash);
}

void* Allocator::allocate_with_hint(std::size_t size, std::size_t alignment,
                                     LifetimeHint hint) noexcept {
  return impl_->do_allocate(size, alignment, hint);
}

void Allocator::deallocate(void* ptr) noexcept {
  impl_->deallocate(ptr);
}

bool Allocator::deallocate_if_owned(void* ptr) noexcept {
  return impl_->deallocate_if_owned(ptr);
}

bool Allocator::owns(const void* ptr) const noexcept {
  if (!ptr) return false;
  return impl_->metadata.lookup(const_cast<void*>(ptr)).has_value();
}

std::size_t Allocator::usable_size(const void* ptr) const noexcept {
  if (!ptr) return 0;
  const auto rec = impl_->metadata.lookup(const_cast<void*>(ptr));
  return rec ? rec->allocated_size : 0;
}

void* Allocator::reallocate(void* ptr, std::size_t new_size) noexcept {
  return reallocate_at_site(ptr, new_size, 0, 0);
}

void* Allocator::reallocate_at_site(void* ptr, std::size_t new_size,
                                    uint64_t site_hash, std::size_t alignment) noexcept {
  if (!ptr) return allocate_at_site(new_size, site_hash, alignment);
  if (!new_size) { deallocate(ptr); return nullptr; }
  const auto rec = impl_->metadata.lookup(ptr);
  if (!rec) return nullptr;
  const std::size_t effective_alignment = alignment ? alignment : rec->alignment;
  if (rec->allocated_size >= new_size && effective_alignment <= rec->alignment) {
    runtime::AllocationRecord updated = *rec;
    updated.requested_size = new_size;
    impl_->metadata.insert(ptr, updated);
    impl_->count_reallocation(rec->requested_size, new_size);
    return ptr;
  }
  void* new_ptr = allocate_at_site(new_size, site_hash, effective_alignment);
  if (!new_ptr) return nullptr;
  std::memcpy(new_ptr, ptr, std::min(rec->requested_size, new_size));
  deallocate(ptr);
  impl_->count_reallocation();
  return new_ptr;
}

bool Allocator::load_policy(const std::string& path) {
  auto opt = PolicyLoader::load(path);
  if (!opt) return false;
  return impl_->install_policy(*opt);
}

bool Allocator::apply_policy(const AllocationPolicy& policy) {
  return impl_->install_policy(policy);
}

void Allocator::clear_policy() noexcept {
  impl_->clear_policy();
}

bool Allocator::has_policy() const noexcept {
  return impl_->router.has_policy();
}

std::string Allocator::active_policy_name() const noexcept {
  return impl_->active_policy_name;
}

AllocatorStatistics Allocator::statistics() const noexcept {
  AllocatorStatistics s;
  for (const auto& counters : impl_->counter_shards) {
    s.total_allocations += counters.allocations.load(std::memory_order_relaxed);
    s.total_deallocations += counters.frees.load(std::memory_order_relaxed);
    s.total_reallocations += counters.reallocations.load(std::memory_order_relaxed);
    s.cache_hits += counters.cache_hits.load(std::memory_order_relaxed);
    s.cache_misses += counters.cache_misses.load(std::memory_order_relaxed);
    s.fallback_allocations += counters.fallback_allocations.load(std::memory_order_relaxed);
    s.policy_routed_allocations += counters.policy_routed_allocations.load(std::memory_order_relaxed);
    s.requested_bytes += counters.requested_bytes.load(std::memory_order_relaxed);
    s.live_bytes += counters.live_requested_bytes.load(std::memory_order_relaxed);
    s.reserved_bytes += counters.live_reserved_bytes.load(std::memory_order_relaxed);
  }

  auto rs = impl_->regions.statistics();
  s.region_bytes_total    = rs.total_reserved;
  s.region_bytes_committed= rs.total_committed;
  s.regions_acquired      = rs.regions_acquired;
  s.regions_released      = rs.regions_released;
  const auto arena_memory = impl_->arenas.memory_usage();
  s.active_arenas = arena_memory.active_arenas;
  s.active_region_reserved_bytes = arena_memory.reserved_bytes;
  s.region_bump_used_bytes = arena_memory.bump_cursor_bytes;
  {
    std::lock_guard<std::mutex> cache_lock(impl_->cache_registry->mutex);
    s.active_thread_caches = static_cast<uint32_t>(impl_->cache_registry->caches.size());
    s.thread_cache_object_bytes =
        static_cast<uint64_t>(impl_->cache_registry->caches.size()) *
        sizeof(runtime::ThreadCache);
    for (const auto* cache : impl_->cache_registry->caches) {
      s.thread_cache_blocks += cache->cached_blocks.load(std::memory_order_relaxed);
      s.thread_cache_payload_bytes +=
          cache->cached_payload_bytes.load(std::memory_order_relaxed);
    }
  }
  s.metadata_bytes        = impl_->metadata.memory_usage_bytes();

  if (s.reserved_bytes > s.live_bytes) {
    s.internal_fragmentation_ratio =
        static_cast<double>(s.reserved_bytes - s.live_bytes)
      / static_cast<double>(s.reserved_bytes);
  }
  return s;
}

void Allocator::reset_statistics() noexcept {
  for (auto& counters : impl_->counter_shards) {
    counters.allocations.store(0, std::memory_order_relaxed);
    counters.frees.store(0, std::memory_order_relaxed);
    counters.reallocations.store(0, std::memory_order_relaxed);
    counters.requested_bytes.store(0, std::memory_order_relaxed);
    counters.fallback_allocations.store(0, std::memory_order_relaxed);
    counters.cache_hits.store(0, std::memory_order_relaxed);
    counters.cache_misses.store(0, std::memory_order_relaxed);
    // Keep live-byte counters intact; reset_statistics only resets cumulative
    // activity counters and may be called while allocations are outstanding.
  }
}

void Allocator::flush_thread_caches() noexcept {
  // No global registry of threads; flushing is done lazily per-thread.
  // This function is a no-op in the current implementation.
}

} // namespace fragmentx

