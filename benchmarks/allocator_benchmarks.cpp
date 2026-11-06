#include <benchmark/benchmark.h>

#include <fragmentx/allocator.hpp>
#include <fragmentx/trace.hpp>
#include "optimizer/candidate_generator.hpp"
#include "runtime/allocation_router.hpp"
#include "runtime/arena_manager.hpp"
#include "runtime/free_list.hpp"
#include "runtime/metadata_store.hpp"
#include "runtime/region_manager.hpp"
#include "runtime/size_classes.hpp"
#include "runtime/thread_cache.hpp"

#include <cstdlib>
#include <cstddef>
#include <cstdint>
#include <array>
#include <vector>
#include <algorithm>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <mutex>
#include <shared_mutex>

#if defined(_WIN32)
#  include <malloc.h>
#elif defined(__APPLE__)
#  include <malloc/malloc.h>
#elif defined(__linux__)
#  include <malloc.h>
#endif

namespace {

// One instance shared by benchmark threads to expose allocator contention.
fragmentx::Allocator& shared_fragmentx_allocator() {
  static fragmentx::Allocator allocator;
  return allocator;
}

fragmentx::runtime::MetadataStore& shared_metadata_store() {
  static fragmentx::runtime::MetadataStore metadata;
  return metadata;
}

std::size_t mixed_size(std::uint64_t& state) {
  state ^= state << 13;
  state ^= state >> 7;
  state ^= state << 17;
  constexpr std::array<std::size_t, 16> sizes{
      16, 17, 24, 33, 48, 64, 65, 96, 129, 192, 257, 384, 513, 1024, 1025, 4093};
  return sizes[static_cast<std::size_t>(state & 15U)];
}

std::uint64_t thread_seed(int thread_index) {
  const auto lane = static_cast<std::uint64_t>(
      static_cast<unsigned int>(thread_index) + 1U);
  return static_cast<std::uint64_t>(0x9e3779b97f4a7c15ULL) ^ lane;
}

std::size_t system_usable_size(void* ptr) {
#if defined(_WIN32)
  return static_cast<std::size_t>(::_msize(ptr));
#elif defined(__APPLE__)
  return static_cast<std::size_t>(::malloc_size(ptr));
#elif defined(__linux__)
  return static_cast<std::size_t>(::malloc_usable_size(ptr));
#else
  return 0;
#endif
}

void benchmark_system_allocator(benchmark::State& state) {
  const auto size = static_cast<std::size_t>(state.range(0));
  for (auto _ : state) {
    void* memory = std::malloc(size);
    benchmark::DoNotOptimize(memory);
    benchmark::ClobberMemory();
    std::free(memory);
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() * static_cast<int64_t>(size));
}

void benchmark_fragmentx_allocator(benchmark::State& state) {
  fragmentx::Allocator allocator;
  const auto size = static_cast<std::size_t>(state.range(0));
  for (auto _ : state) {
    void* memory = allocator.allocate(size);
    benchmark::DoNotOptimize(memory);
    benchmark::ClobberMemory();
    allocator.deallocate(memory);
  }
  state.SetItemsProcessed(state.iterations());
  state.SetBytesProcessed(state.iterations() * static_cast<int64_t>(size));
}

void benchmark_system_mixed_size(benchmark::State& state) {
  std::uint64_t rng = thread_seed(state.thread_index());
  for (auto _ : state) {
    void* memory = std::malloc(mixed_size(rng));
    benchmark::DoNotOptimize(memory);
    benchmark::ClobberMemory();
    std::free(memory);
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_fragmentx_mixed_size(benchmark::State& state) {
  auto& allocator = shared_fragmentx_allocator();
  std::uint64_t rng = thread_seed(state.thread_index());
  for (auto _ : state) {
    void* memory = allocator.allocate(mixed_size(rng));
    benchmark::DoNotOptimize(memory);
    benchmark::ClobberMemory();
    allocator.deallocate(memory);
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_system_reallocate(benchmark::State& state) {
  for (auto _ : state) {
    void* memory = std::malloc(64);
    benchmark::DoNotOptimize(memory);
    memory = std::realloc(memory, 512);
    benchmark::DoNotOptimize(memory);
    memory = std::realloc(memory, 32);
    benchmark::DoNotOptimize(memory);
    std::free(memory);
  }
}

void benchmark_fragmentx_reallocate(benchmark::State& state) {
  auto& allocator = shared_fragmentx_allocator();
  for (auto _ : state) {
    void* memory = allocator.allocate(64);
    benchmark::DoNotOptimize(memory);
    memory = allocator.reallocate(memory, 512);
    benchmark::DoNotOptimize(memory);
    memory = allocator.reallocate(memory, 32);
    benchmark::DoNotOptimize(memory);
    allocator.deallocate(memory);
  }
}

void benchmark_system_live_set(benchmark::State& state) {
  constexpr std::size_t live_count = 64;
  std::array<void*, live_count> live{};
  std::uint64_t rng = thread_seed(state.thread_index());
  for (auto& ptr : live) ptr = std::malloc(mixed_size(rng));
  std::size_t cursor = 0;
  for (auto _ : state) {
    std::free(live[cursor]);
    live[cursor] = std::malloc(mixed_size(rng));
    benchmark::DoNotOptimize(live[cursor]);
    cursor = (cursor + 1) % live_count;
  }
  for (auto* ptr : live) std::free(ptr);
  state.SetItemsProcessed(state.iterations());
}

void benchmark_fragmentx_live_set(benchmark::State& state) {
  constexpr std::size_t live_count = 64;
  auto& allocator = shared_fragmentx_allocator();
  std::array<void*, live_count> live{};
  std::uint64_t rng = thread_seed(state.thread_index());
  for (auto& ptr : live) ptr = allocator.allocate(mixed_size(rng));
  std::size_t cursor = 0;
  for (auto _ : state) {
    allocator.deallocate(live[cursor]);
    live[cursor] = allocator.allocate(mixed_size(rng));
    benchmark::DoNotOptimize(live[cursor]);
    cursor = (cursor + 1) % live_count;
  }
  for (auto* ptr : live) allocator.deallocate(ptr);
  state.SetItemsProcessed(state.iterations());
}

template <typename Allocate, typename Deallocate>
void run_request_object_graph(Allocate&& allocate, Deallocate&& deallocate) {
  constexpr std::size_t object_count = 128;
  constexpr std::size_t short_lived_count = 112;
  std::array<void*, object_count> pointers{};
  std::array<std::size_t, object_count> sizes{};
  std::uint64_t checksum = 0;
  for (std::size_t i = 0; i < object_count; ++i) {
    sizes[i] = i < short_lived_count
        ? 32 + ((i * 97) % 481)
        : 1024 + ((i * 193) % 3073);
    pointers[i] = allocate(sizes[i]);
    if (!pointers[i]) continue;
    auto* bytes = static_cast<unsigned char*>(pointers[i]);
    for (std::size_t offset = 0; offset < sizes[i]; offset += 64) {
      bytes[offset] = static_cast<unsigned char>((offset + i) & 0xffU);
      checksum += bytes[offset];
    }
  }
  for (std::size_t i = 0; i < short_lived_count; ++i)
    if (pointers[i]) deallocate(pointers[i]);
  for (std::size_t i = short_lived_count; i < object_count; ++i)
    if (pointers[i]) deallocate(pointers[i]);
  benchmark::DoNotOptimize(checksum);
}

void benchmark_application_workload_system(benchmark::State& state) {
  for (auto _ : state) {
    run_request_object_graph(
        [](std::size_t size) { return std::malloc(size); },
        [](void* ptr) { std::free(ptr); });
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_application_workload_fragmentx(benchmark::State& state) {
  auto& allocator = shared_fragmentx_allocator();
  for (auto _ : state) {
    run_request_object_graph(
        [&allocator](std::size_t size) { return allocator.allocate(size); },
        [&allocator](void* ptr) { allocator.deallocate(ptr); });
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_system_fragmentation(benchmark::State& state) {
  constexpr std::size_t object_count = 256;
  std::array<void*, object_count> pointers{};
  std::array<std::size_t, object_count> sizes{};
  std::array<std::size_t, object_count> usable_sizes{};
  std::uint64_t rng = thread_seed(0);
  for (auto _ : state) {
    std::uint64_t requested_live = 0;
    std::uint64_t usable_live = 0;
    for (std::size_t i = 0; i < object_count; ++i) {
      sizes[i] = mixed_size(rng);
      pointers[i] = std::malloc(sizes[i]);
      benchmark::DoNotOptimize(pointers[i]);
      requested_live += sizes[i];
      usable_sizes[i] = system_usable_size(pointers[i]);
      usable_live += usable_sizes[i];
    }
    for (std::size_t i = 1; i < object_count; i += 2) {
      std::free(pointers[i]);
      requested_live -= sizes[i];
      usable_live -= usable_sizes[i];
    }
    state.counters["live_requested_bytes"] = static_cast<double>(requested_live);
    state.counters["live_usable_bytes"] = static_cast<double>(usable_live);
    state.counters["internal_fragmentation_ratio"] = usable_live
        ? static_cast<double>(usable_live - requested_live) / static_cast<double>(usable_live)
        : 0.0;
    for (std::size_t i = 0; i < object_count; i += 2) std::free(pointers[i]);
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_fragmentx_fragmentation(benchmark::State& state) {
  constexpr std::size_t object_count = 256;
  fragmentx::Allocator allocator;
  std::array<void*, object_count> pointers{};
  std::uint64_t rng = thread_seed(0);
  for (auto _ : state) {
    for (auto& ptr : pointers) {
      ptr = allocator.allocate(mixed_size(rng));
      benchmark::DoNotOptimize(ptr);
    }
    for (std::size_t i = 1; i < object_count; i += 2)
      allocator.deallocate(pointers[i]);
    const auto stats = allocator.statistics();
    state.counters["live_requested_bytes"] = static_cast<double>(stats.live_bytes);
    state.counters["live_reserved_bytes"] = static_cast<double>(stats.reserved_bytes);
    state.counters["region_bytes_total"] = static_cast<double>(stats.region_bytes_total);
    state.counters["internal_fragmentation_ratio"] = stats.internal_fragmentation_ratio;
    for (std::size_t i = 0; i < object_count; i += 2)
      allocator.deallocate(pointers[i]);
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_metadata_insert_take(benchmark::State& state) {
  auto& metadata = shared_metadata_store();
  fragmentx::runtime::AllocationRecord record;
  record.requested_size = 64;
  record.allocated_size = 64;
  auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
      0x10000U + static_cast<unsigned int>(state.thread_index()) * 16U));
  for (auto _ : state) {
    metadata.insert(ptr, record);
    benchmark::ClobberMemory();
    benchmark::DoNotOptimize(metadata.take(ptr));
  }
  state.SetItemsProcessed(state.iterations());
}

void benchmark_metadata_lookup(benchmark::State& state) {
  auto& metadata = shared_metadata_store();
  fragmentx::runtime::AllocationRecord record;
  record.requested_size = 64;
  record.allocated_size = 64;
  auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
      0x20000U + static_cast<unsigned int>(state.thread_index()) * 16U));
  metadata.insert(ptr, record);
  for (auto _ : state) {
    benchmark::DoNotOptimize(metadata.lookup(ptr));
  }
  metadata.remove(ptr);
  state.SetItemsProcessed(state.iterations());
}

void benchmark_metadata_insert(benchmark::State& state) {
  constexpr std::size_t batch_size = 256;
  fragmentx::runtime::MetadataStore metadata(4096);
  fragmentx::runtime::AllocationRecord record;
  record.requested_size = 64;
  record.allocated_size = 64;
  std::array<void*, batch_size> pointers{};
  for (std::size_t i = 0; i < batch_size; ++i)
    pointers[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x300000U + static_cast<unsigned int>(state.thread_index()) * 0x100000U + i * 16U));
  for (auto _ : state) {
    state.PauseTiming();
    for (void* ptr : pointers) (void)metadata.take(ptr);
    state.ResumeTiming();
    for (void* ptr : pointers) {
      record.ptr = ptr;
      metadata.insert(ptr, record);
    }
    benchmark::ClobberMemory();
  }
  state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(batch_size));
}

void benchmark_metadata_take(benchmark::State& state) {
  constexpr std::size_t batch_size = 256;
  fragmentx::runtime::MetadataStore metadata(4096);
  fragmentx::runtime::AllocationRecord record;
  record.requested_size = 64;
  record.allocated_size = 64;
  std::array<void*, batch_size> pointers{};
  for (std::size_t i = 0; i < batch_size; ++i) {
    pointers[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x400000U + static_cast<unsigned int>(state.thread_index()) * 0x100000U + i * 16U));
    record.ptr = pointers[i];
    metadata.insert(pointers[i], record);
  }
  bool initialized = true;
  for (auto _ : state) {
    if (!initialized) {
      state.PauseTiming();
      for (void* ptr : pointers) {
        record.ptr = ptr;
        metadata.insert(ptr, record);
      }
      state.ResumeTiming();
    }
    for (void* ptr : pointers) benchmark::DoNotOptimize(metadata.take(ptr));
    initialized = false;
  }
  state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(batch_size));
}

void benchmark_metadata_remove(benchmark::State& state) {
  constexpr std::size_t batch_size = 256;
  fragmentx::runtime::MetadataStore metadata(4096);
  fragmentx::runtime::AllocationRecord record;
  record.requested_size = 64;
  record.allocated_size = 64;
  std::array<void*, batch_size> pointers{};
  for (std::size_t i = 0; i < batch_size; ++i) {
    pointers[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x500000U + static_cast<unsigned int>(state.thread_index()) * 0x100000U + i * 16U));
    record.ptr = pointers[i];
    metadata.insert(pointers[i], record);
  }
  bool initialized = true;
  for (auto _ : state) {
    if (!initialized) {
      state.PauseTiming();
      for (void* ptr : pointers) {
        record.ptr = ptr;
        metadata.insert(ptr, record);
      }
      state.ResumeTiming();
    }
    for (void* ptr : pointers) benchmark::DoNotOptimize(metadata.remove(ptr));
    initialized = false;
  }
  state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(batch_size));
}

void benchmark_metadata_probe_diagnostics(benchmark::State& state) {
  const std::size_t object_count = static_cast<std::size_t>(state.range(0));
  fragmentx::runtime::MetadataStore metadata(std::max<std::size_t>(
      object_count * 2, 64));
  std::vector<void*> pointers;
  pointers.reserve(object_count);
  fragmentx::runtime::AllocationRecord record;
  for (std::size_t i = 0; i < object_count; ++i) {
    void* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x10000000U + i * 64U));
    pointers.push_back(ptr);
    record.ptr = ptr;
    record.requested_size = 64;
    record.allocated_size = 64;
    metadata.insert(ptr, record);
  }
  // Compare the allocator's production default reservation policy with the
  // explicitly sized table above. Diagnostics remain outside timed work.
  fragmentx::runtime::MetadataStore default_capacity_metadata;
  for (void* ptr : pointers) {
    record.ptr = ptr;
    default_capacity_metadata.insert(ptr, record);
  }
  const auto default_diagnostics = default_capacity_metadata.probe_diagnostics();
  state.counters["default_capacity_metadata_bytes"] = static_cast<double>(
      default_capacity_metadata.memory_usage_bytes());
  state.counters["default_capacity_table_slots"] = static_cast<double>(
      default_diagnostics.table_slots);
  state.counters["default_capacity_shards"] = static_cast<double>(
      default_diagnostics.shard_count);
  for (std::size_t i = 0; i < pointers.size(); i += 2)
    (void)metadata.take(pointers[i]);
  const auto diagnostics = metadata.probe_diagnostics();
  state.counters["table_slots"] = static_cast<double>(diagnostics.table_slots);
  state.counters["shard_count"] = static_cast<double>(diagnostics.shard_count);
  state.counters["live_entries"] = static_cast<double>(diagnostics.live_entries);
  state.counters["tombstones"] = static_cast<double>(diagnostics.tombstones);
  state.counters["metadata_bytes"] = static_cast<double>(metadata.memory_usage_bytes());
  state.counters["metadata_bytes_per_live_entry"] = diagnostics.live_entries
      ? static_cast<double>(metadata.memory_usage_bytes()) /
            static_cast<double>(diagnostics.live_entries)
      : 0.0;
  state.counters["successful_probe_mean"] = diagnostics.live_entries
      ? static_cast<double>(diagnostics.successful_probe_total) /
            static_cast<double>(diagnostics.live_entries)
      : 0.0;
  state.counters["successful_probe_p95"] =
      static_cast<double>(diagnostics.successful_probe_p95);
  state.counters["successful_probe_max"] =
      static_cast<double>(diagnostics.successful_probe_max);
  std::size_t observed_p95 = diagnostics.successful_probe_p95;
  for (auto _ : state) benchmark::DoNotOptimize(observed_p95);
  state.SetItemsProcessed(state.iterations());
}

void benchmark_default_routing(benchmark::State& state) {
  fragmentx::runtime::AllocationRouter router;
  for (auto _ : state) {
    benchmark::DoNotOptimize(router.route(
        static_cast<std::size_t>(state.range(0)), alignof(std::max_align_t), 0,
        fragmentx::LifetimeHint::Unknown));
  }
}

void benchmark_policy_routing(benchmark::State& state) {
  const auto assignment_count = static_cast<std::size_t>(state.range(0));
  fragmentx::runtime::AllocationRouter router;
  fragmentx::AllocationPolicy policy;
  policy.name = "routing-benchmark";
  policy.strategy = "RoutingBenchmark";
  fragmentx::PolicyArena arena;
  arena.id = 7;
  arena.config.type = fragmentx::ArenaType::GeneralPurpose;
  arena.config.label = "routing-benchmark";
  policy.arenas.push_back(arena);
  policy.arena_assignments.reserve(assignment_count);
  for (std::size_t i = 0; i < assignment_count; ++i)
    policy.arena_assignments.push_back({0x1000U + i, 7, 1.0});
  router.load_policy(policy);
  const std::uint64_t target_site = 0x1000U + assignment_count - 1;
  for (auto _ : state) {
    benchmark::DoNotOptimize(router.route(
        128, alignof(std::max_align_t), target_site,
        fragmentx::LifetimeHint::Unknown));
  }
  state.counters["site_assignments"] = static_cast<double>(assignment_count);
}

void benchmark_policy_routing_known_active(benchmark::State& state) {
  const auto assignment_count = static_cast<std::size_t>(state.range(0));
  fragmentx::runtime::AllocationRouter router;
  fragmentx::AllocationPolicy policy;
  policy.name = "routing-known-active-benchmark";
  policy.strategy = "RoutingBenchmark";
  fragmentx::PolicyArena arena;
  arena.id = 7;
  arena.config.type = fragmentx::ArenaType::GeneralPurpose;
  arena.config.label = "routing-known-active-benchmark";
  policy.arenas.push_back(arena);
  policy.arena_assignments.reserve(assignment_count);
  for (std::size_t i = 0; i < assignment_count; ++i)
    policy.arena_assignments.push_back({0x1000U + i, 7, 1.0});
  router.load_policy(policy);
  const std::uint64_t target_site = 0x1000U + assignment_count - 1;
  for (auto _ : state) {
    benchmark::DoNotOptimize(router.route_policy(
        128, alignof(std::max_align_t), target_site,
        fragmentx::LifetimeHint::Unknown));
  }
  state.counters["site_assignments"] = static_cast<double>(assignment_count);
}

void benchmark_adaptive_policy_routing(benchmark::State& state) {
  fragmentx::runtime::AllocationRouter router;
  fragmentx::AllocationPolicy policy;
  policy.name = "adaptive-routing-forensics";
  policy.strategy = "Forensics";
  fragmentx::PolicyArena arena;
  arena.id = 7;
  arena.config.label = "adaptive-routing-forensics";
  arena.config.size_classes = {
      8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512,
      768, 1024, 1536, 2048, 3072, 4096};
  policy.arenas.push_back(arena);
  policy.arena_assignments.push_back({0xF005, 7, 1.0});
  router.load_policy(policy);
  for (auto _ : state)
    benchmark::DoNotOptimize(router.route(
        129, alignof(std::max_align_t), 0xF005,
        fragmentx::LifetimeHint::Unknown));
}

void benchmark_size_class_lookup(benchmark::State& state) {
  const auto size = static_cast<std::size_t>(state.range(0));
  for (auto _ : state)
    benchmark::DoNotOptimize(fragmentx::runtime::SizeClassManager::class_index(size));
}

void benchmark_free_list_pair(benchmark::State& state) {
  fragmentx::runtime::FreeList list;
  alignas(std::max_align_t) std::array<std::byte, 64> block{};
  for (auto _ : state) {
    list.push(block.data());
    benchmark::DoNotOptimize(list.pop());
  }
}

void benchmark_thread_cache_pair(benchmark::State& state) {
  fragmentx::runtime::ThreadLocalFreeList<> cache;
  alignas(std::max_align_t) std::array<std::byte, 64> block{};
  for (auto _ : state) {
    cache.push(block.data());
    benchmark::DoNotOptimize(cache.pop());
  }
}

void benchmark_shared_lock_cycle(benchmark::State& state) {
  std::shared_mutex mutex;
  for (auto _ : state) {
    std::shared_lock lock(mutex);
    benchmark::DoNotOptimize(lock);
  }
}

void benchmark_arena_manager_lookup(benchmark::State& state) {
  fragmentx::runtime::RegionManager regions;
  fragmentx::runtime::ArenaManager arenas(regions, 4096);
  uint32_t target = 0;
  for (int64_t i = 0; i < state.range(0); ++i) {
    fragmentx::ArenaConfig config;
    config.initial_size = 4096;
    config.label = "lookup-forensics";
    target = arenas.create_arena(config);
  }
  for (auto _ : state)
    benchmark::DoNotOptimize(arenas.get_arena(target));
  state.counters["arena_count"] = static_cast<double>(state.range(0));
}

void benchmark_region_bump_alloc(benchmark::State& state) {
  constexpr std::size_t capacity = 256 * 1024 * 1024;
  auto* base = static_cast<std::byte*>(std::malloc(capacity));
  if (!base) {
    state.SkipWithError("region backing allocation failed");
    return;
  }
  fragmentx::runtime::Region region{};
  region.base = base;
  region.size = capacity;
  for (auto _ : state) {
    void* ptr = region.bump_alloc(64, 16);
    if (!ptr) {
      region.cursor = 0;
      ptr = region.bump_alloc(64, 16);
    }
    benchmark::DoNotOptimize(ptr);
  }
  std::free(base);
}

void benchmark_region_acquire_release(benchmark::State& state) {
  fragmentx::runtime::RegionManager regions;
  for (auto _ : state) {
    auto* region = regions.acquire(64 * 1024);
    benchmark::DoNotOptimize(region);
    if (region) regions.release(region);
  }
}

void benchmark_arena_allocate_free(benchmark::State& state) {
  fragmentx::runtime::RegionManager regions;
  fragmentx::runtime::ArenaManager manager(regions, 64 * 1024 * 1024);
  fragmentx::ArenaConfig config;
  config.initial_size = 64 * 1024 * 1024;
  config.label = "arena-path-forensics";
  const auto id = manager.create_arena(config);
  auto* arena = manager.get_arena(id);
  if (!arena) {
    state.SkipWithError("arena setup failed");
    return;
  }
  constexpr std::size_t object_size = 64;
  constexpr uint32_t class_idx = 3;
  for (auto _ : state) {
    void* ptr = arena->allocate(object_size, 16, class_idx);
    benchmark::DoNotOptimize(ptr);
    arena->deallocate(ptr, class_idx);
  }
}

enum class StrategyWorkload : int64_t { ArbitrarySizes = 0, CanonicalSizes = 1 };

std::size_t strategy_size(std::size_t index, StrategyWorkload workload) {
  if (workload == StrategyWorkload::CanonicalSizes) {
    constexpr std::array<std::size_t, 6> sizes{16, 32, 64, 128, 256, 512};
    return sizes[index % sizes.size()];
  }
  return 1 + ((index * 73 + index * index * 3) % 1024);
}

fragmentx::WorkloadModel make_size_strategy_model(StrategyWorkload workload) {
  fragmentx::WorkloadModel model;
  fragmentx::AllocationSiteProfile site;
  site.site_hash = 0xA001;
  site.thread_count = 1;
  site.total_allocations = 128;
  for (std::size_t i = 0; i < 128; ++i)
    site.size_dist.exact_counts[strategy_size(i, workload)]++;
  std::uint64_t total = 0;
  for (const auto& [size, count] : site.size_dist.exact_counts) {
    total += size * count;
    site.size_dist.min_bytes = site.size_dist.min_bytes == 0
        ? size : std::min<uint64_t>(site.size_dist.min_bytes, size);
    site.size_dist.max_bytes = std::max<uint64_t>(site.size_dist.max_bytes, size);
  }
  site.total_bytes = total;
  site.size_dist.mean_bytes = static_cast<double>(total) / 128.0;
  site.peak_live_bytes = total;
  site.peak_concurrent_live = 128;
  model.total_allocations = 128;
  model.sites.emplace(site.site_hash, std::move(site));
  model.sites_by_count.push_back(0xA001);
  return model;
}

fragmentx::WorkloadModel make_lifetime_strategy_model(bool phase_separated) {
  fragmentx::WorkloadModel model;
  model.total_allocations = 120;
  for (uint64_t site_hash : {uint64_t{0xB001}, uint64_t{0xB002}}) {
    fragmentx::AllocationSiteProfile site;
    site.site_hash = site_hash;
    site.total_allocations = site_hash == 0xB001 ? 96 : 24;
    site.thread_count = 1;
    site.peak_live_bytes = site_hash == 0xB001 ? 3072 : 48 * 1024;
    site.peak_concurrent_live = site_hash == 0xB001 ? 96 : 24;
    site.lifetime.mean_ns = phase_separated
        ? (site_hash == 0xB001 ? 1'000.0 : 100'000.0) : 10'000.0;
    site.lifetime.sample_count = site.total_allocations;
    model.sites.emplace(site_hash, std::move(site));
    model.sites_by_count.push_back(site_hash);
  }
  return model;
}

fragmentx::WorkloadModel make_site_strategy_model() {
  fragmentx::WorkloadModel model;
  model.total_allocations = 2048;
  fragmentx::AllocationSiteProfile site;
  site.site_hash = 0xC001;
  site.total_allocations = 2048;
  site.thread_count = 1;
  site.size_dist.cv = 0.0;
  site.size_dist.min_bytes = 64;
  site.size_dist.max_bytes = 64;
  site.size_dist.mean_bytes = 64.0;
  site.peak_live_bytes = 64 * 64;
  site.peak_concurrent_live = 64;
  model.sites.emplace(site.site_hash, std::move(site));
  model.sites_by_count.push_back(0xC001);
  return model;
}

std::array<std::unique_ptr<fragmentx::Allocator>, 5> strategy_allocators;
std::mutex strategy_allocators_mutex;

fragmentx::Allocator& get_strategy_allocator(
    std::size_t slot, const fragmentx::AllocationPolicy& policy) {
  std::lock_guard<std::mutex> lock(strategy_allocators_mutex);
  if (!strategy_allocators[slot]) {
    auto allocator = std::make_unique<fragmentx::Allocator>();
    if (!allocator->apply_policy(policy))
      std::abort();
    strategy_allocators[slot] = std::move(allocator);
  }
  return *strategy_allocators[slot];
}

template <typename Allocate, typename Deallocate, typename Metrics>
void run_size_distribution(benchmark::State& state, StrategyWorkload workload,
                           Allocate&& allocate, Deallocate&& deallocate,
                           Metrics&& collect_metrics) {
  constexpr std::size_t kCount = 128;
  const uint64_t site = 0xA001;
  std::array<std::size_t, kCount> sizes{};
  for (std::size_t i = 0; i < kCount; ++i) sizes[i] = strategy_size(i, workload);
  std::array<void*, kCount> pointers{};

  // Sample the half-live set once; its cost is amortized over the benchmark
  // run and the metric is excluded from timed iterations by using counters.
  std::uint64_t requested_live = 0;
  for (std::size_t i = 0; i < kCount; ++i) {
    pointers[i] = allocate(sizes[i], site);
    if (pointers[i]) requested_live += sizes[i];
  }
  for (std::size_t i = 1; i < kCount; i += 2) {
    if (!pointers[i]) continue;
    requested_live -= sizes[i];
    deallocate(pointers[i]);
    pointers[i] = nullptr;
  }
  collect_metrics(state, requested_live, pointers, sizes);
  for (std::size_t i = 0; i < kCount; i += 2) {
    if (pointers[i]) deallocate(pointers[i]);
    pointers[i] = nullptr;
  }
  for (auto _ : state) {
    for (std::size_t i = 0; i < kCount; ++i) {
      pointers[i] = allocate(sizes[i], site);
      benchmark::DoNotOptimize(pointers[i]);
    }
    for (std::size_t i = 1; i < kCount; i += 2) deallocate(pointers[i]);
    for (std::size_t i = 0; i < kCount; i += 2) deallocate(pointers[i]);
  }
  state.SetItemsProcessed(state.iterations() *
      static_cast<int64_t>(kCount * 2));
}

void collect_system_size_metrics(
    benchmark::State& state, uint64_t requested_live,
    const std::array<void*, 128>& pointers,
    const std::array<std::size_t, 128>& sizes) {
  uint64_t usable_live = 0;
  for (std::size_t i = 0; i < pointers.size(); ++i)
    if (pointers[i]) usable_live += system_usable_size(pointers[i]);
  state.counters["half_live_requested_bytes"] = benchmark::Counter(
      static_cast<double>(requested_live), benchmark::Counter::kAvgThreads);
  state.counters["measured_internal_fragmentation_ratio"] = benchmark::Counter(
      usable_live ? static_cast<double>(usable_live - requested_live) /
          static_cast<double>(usable_live) : 0.0,
      benchmark::Counter::kAvgThreads);
  state.counters["allocator_usable_bytes"] = benchmark::Counter(
      static_cast<double>(usable_live), benchmark::Counter::kAvgThreads);
  (void)sizes;
}

void collect_fragmentx_size_metrics(
    benchmark::State& state, uint64_t requested_live,
    const std::array<void*, 128>& pointers,
    const std::array<std::size_t, 128>& sizes,
    const std::vector<std::size_t>* custom_classes) {
  // Compute each worker's exact class-rounded live capacity from the
  // allocation policy. Reading global allocator counters here would mix
  // concurrent benchmark workers at different setup phases.
  uint64_t reserved_live = 0;
  for (std::size_t i = 0; i < pointers.size(); ++i) {
    if (!pointers[i]) continue;
    std::size_t allocated = fragmentx::runtime::SizeClassManager::round_up(sizes[i]);
    if (custom_classes) {
      const auto bucket = std::lower_bound(
          custom_classes->begin(), custom_classes->end(), sizes[i]);
      if (bucket != custom_classes->end()) allocated = *bucket;
    }
    reserved_live += allocated;
  }
  state.counters["half_live_requested_bytes"] = benchmark::Counter(
      static_cast<double>(requested_live), benchmark::Counter::kAvgThreads);
  state.counters["policy_derived_internal_slack_ratio"] =
      benchmark::Counter(reserved_live
          ? static_cast<double>(reserved_live - requested_live) /
                static_cast<double>(reserved_live)
          : 0.0,
                          benchmark::Counter::kAvgThreads);
  state.counters["class_rounded_reserved_bytes"] = benchmark::Counter(
      static_cast<double>(reserved_live), benchmark::Counter::kAvgThreads);
}

void benchmark_strategy_sizes_system(benchmark::State& state) {
  const auto workload = static_cast<StrategyWorkload>(state.range(0));
  run_size_distribution(state, workload,
      [](std::size_t size, uint64_t) { return std::malloc(size); },
      [](void* ptr) { std::free(ptr); }, collect_system_size_metrics);
}

void benchmark_strategy_sizes_fragmentx_default(benchmark::State& state) {
  const auto workload = static_cast<StrategyWorkload>(state.range(0));
  auto& allocator = shared_fragmentx_allocator();
  run_size_distribution(state, workload,
      [&allocator](std::size_t size, uint64_t site) {
        return allocator.allocate_at_site(size, site);
      },
      [&allocator](void* ptr) { allocator.deallocate(ptr); },
      [](benchmark::State& metrics_state, uint64_t requested,
          const std::array<void*, 128>& pointers,
          const std::array<std::size_t, 128>& sizes) {
        collect_fragmentx_size_metrics(metrics_state, requested, pointers, sizes,
                                       nullptr);
      });
}

void benchmark_strategy_sizes_adaptive(benchmark::State& state) {
  const auto workload = static_cast<StrategyWorkload>(state.range(0));
  auto model = make_size_strategy_model(workload);
  auto policy = fragmentx::optimizer::CandidateGenerator::
      make_adaptive_size_classes(model);
  const auto& custom_classes = policy.arenas.front().config.size_classes;
  const std::size_t slot = workload == StrategyWorkload::ArbitrarySizes ? 0 : 1;
  auto& allocator = get_strategy_allocator(slot, policy);
  run_size_distribution(state, workload,
      [&allocator](std::size_t size, uint64_t site) {
        return allocator.allocate_at_site(size, site);
      },
      [&allocator](void* ptr) { allocator.deallocate(ptr); },
      [&custom_classes](benchmark::State& metrics_state, uint64_t requested,
          const std::array<void*, 128>& pointers,
          const std::array<std::size_t, 128>& sizes) {
        collect_fragmentx_size_metrics(metrics_state, requested, pointers, sizes,
                                       &custom_classes);
      });
}

template <typename Allocate, typename Deallocate>
void run_lifetime_distribution(benchmark::State& state, bool phase_separated,
                               Allocate&& allocate, Deallocate&& deallocate) {
  constexpr std::size_t kShortCount = 96;
  constexpr std::size_t kLongCount = 24;
  std::array<void*, kLongCount> long_lived{};
  std::array<void*, kShortCount> short_lived{};
  for (auto _ : state) {
    if (phase_separated) {
      for (std::size_t i = 0; i < kLongCount; ++i)
        long_lived[i] = allocate(2048, 0xB002);
      for (std::size_t phase = 0; phase < 4; ++phase) {
        for (std::size_t i = 0; i < kShortCount; ++i)
          short_lived[i] = allocate(16 + ((i * 13 + phase * 7) % 48), 0xB001);
        for (void* ptr : short_lived) deallocate(ptr);
      }
      for (void* ptr : long_lived) deallocate(ptr);
    } else {
      for (std::size_t i = 0; i < kLongCount; ++i)
        long_lived[i] = allocate(2048, 0xB002);
      for (std::size_t i = 0; i < kShortCount; ++i)
        short_lived[i] = allocate(16 + ((i * 13) % 48), 0xB001);
      for (void* ptr : short_lived) deallocate(ptr);
      for (void* ptr : long_lived) deallocate(ptr);
    }
  }
  state.SetItemsProcessed(state.iterations() * static_cast<int64_t>(
      phase_separated ? (kLongCount + kShortCount * 4) * 2
                      : (kLongCount + kShortCount) * 2));
}

void benchmark_strategy_lifetime_system(benchmark::State& state) {
  const bool phase = state.range(0) == 1;
  run_lifetime_distribution(state, phase,
      [](std::size_t size, uint64_t) { return std::malloc(size); },
      [](void* ptr) { std::free(ptr); });
}

void benchmark_strategy_lifetime_fragmentx_default(benchmark::State& state) {
  const bool phase = state.range(0) == 1;
  auto& allocator = shared_fragmentx_allocator();
  const auto stats = allocator.statistics();
  state.counters["region_bytes_total"] = benchmark::Counter(
      static_cast<double>(stats.region_bytes_total), benchmark::Counter::kAvgThreads);
  run_lifetime_distribution(state, phase,
      [&allocator](std::size_t size, uint64_t site) {
        return allocator.allocate_at_site(size, site);
      },
      [&allocator](void* ptr) { allocator.deallocate(ptr); });
}

void benchmark_strategy_lifetime_policy(benchmark::State& state) {
  const bool phase = state.range(0) == 1;
  const std::size_t slot = phase ? 2 : 3;
  auto policy = fragmentx::optimizer::CandidateGenerator::
      make_lifetime_grouped(make_lifetime_strategy_model(phase));
  auto& allocator = get_strategy_allocator(slot, policy);
  const auto stats = allocator.statistics();
  state.counters["region_bytes_total"] = benchmark::Counter(
      static_cast<double>(stats.region_bytes_total), benchmark::Counter::kAvgThreads);
  state.counters["active_arenas"] = benchmark::Counter(
      static_cast<double>(stats.active_arenas), benchmark::Counter::kAvgThreads);
  run_lifetime_distribution(state, phase,
      [&allocator](std::size_t size, uint64_t site) {
        return allocator.allocate_at_site(size, site);
      },
      [&allocator](void* ptr) { allocator.deallocate(ptr); });
}

void benchmark_strategy_site_system(benchmark::State& state) {
  const bool many_sites = state.range(0) == 1;
  for (auto _ : state) {
    for (std::size_t i = 0; i < 128; ++i) {
      void* ptr = std::malloc(64);
      benchmark::DoNotOptimize(ptr);
      std::free(ptr);
    }
  }
  state.SetItemsProcessed(state.iterations() * 256);
  state.counters["many_allocation_sites"] = benchmark::Counter(
      many_sites ? 128.0 : 1.0, benchmark::Counter::kAvgThreads);
}

void benchmark_strategy_site_default(benchmark::State& state) {
  const bool many_sites = state.range(0) == 1;
  auto& allocator = shared_fragmentx_allocator();
  for (auto _ : state) {
    for (std::size_t i = 0; i < 128; ++i) {
      const uint64_t site = 0xC001 + (many_sites ? i : 0);
      void* ptr = allocator.allocate_at_site(64, site);
      benchmark::DoNotOptimize(ptr);
      allocator.deallocate(ptr);
    }
  }
  state.SetItemsProcessed(state.iterations() * 256);
  state.counters["many_allocation_sites"] = benchmark::Counter(
      many_sites ? 128.0 : 1.0, benchmark::Counter::kAvgThreads);
}

void benchmark_strategy_site_specialized(benchmark::State& state) {
  const bool many_sites = state.range(0) == 1;
  const auto policy = fragmentx::optimizer::CandidateGenerator::
      make_site_specialized(make_site_strategy_model());
  auto& allocator = get_strategy_allocator(4, policy);
  for (auto _ : state) {
    for (std::size_t i = 0; i < 128; ++i) {
      const uint64_t site = 0xC001 + (many_sites ? i : 0);
      void* ptr = allocator.allocate_at_site(64, site);
      benchmark::DoNotOptimize(ptr);
      allocator.deallocate(ptr);
    }
  }
  state.SetItemsProcessed(state.iterations() * 256);
  state.counters["many_allocation_sites"] = benchmark::Counter(
      many_sites ? 128.0 : 1.0, benchmark::Counter::kAvgThreads);
}

struct TraceAddress {
  std::uint64_t address = 0;
  std::uint32_t process = 0;
  bool operator==(const TraceAddress&) const = default;
};

struct TraceAddressHash {
  std::size_t operator()(const TraceAddress& key) const noexcept {
    const std::uint64_t value = key.address ^
        (static_cast<std::uint64_t>(key.process) << 32U);
    return static_cast<std::size_t>(value ^ (value >> 33U));
  }
};

struct TraceOperation {
  std::uint64_t timestamp_ns = 0;
  TraceAddress address;
  std::size_t allocation_index = 0;
  std::size_t size = 0;
  bool allocate = false;
};

struct TraceInput {
  std::vector<TraceOperation> operations;
  std::size_t address_count = 0;
  std::string error;
};

const TraceInput& trace_input() {
  static const TraceInput input = [] {
    TraceInput result;
    const char* path = std::getenv("FRAGMENTX_BENCH_TRACE");
    if (!path || !*path) {
      result.error = "set FRAGMENTX_BENCH_TRACE to a valid .fxtrace file";
      return result;
    }
    std::unique_ptr<fragmentx::TraceReader> reader(
        fragmentx::TraceReader::create_file_reader());
    if (!reader->open(path)) {
      result.error = "cannot open trace: " + reader->error();
      return result;
    }
    const bool process_scoped =
        (reader->header().reserved[0] &
         fragmentx::TRACE_HEADER_FLAG_PROCESS_SCOPED_ADDRESSES) != 0;
    reader->iterate_events([&](const fragmentx::AllocationEvent& event) {
      const auto process = process_scoped
          ? static_cast<std::uint32_t>(event.thread_id >> 32U) : 0U;
      const TraceAddress address{event.address, process};
      if (event.requested_size > static_cast<std::uint64_t>(
              std::numeric_limits<std::size_t>::max())) {
        result.error = "trace contains an allocation too large for this platform";
        return false;
      }
      result.operations.push_back(TraceOperation{
          event.timestamp_ns, address, 0,
          static_cast<std::size_t>(event.requested_size), true});
      if (event.free_timestamp_ns != 0) {
        result.operations.push_back(TraceOperation{
            event.free_timestamp_ns, address, 0, 0, false});
      }
      return true;
    });
    if (!reader->error().empty()) result.error = reader->error();
    std::stable_sort(result.operations.begin(), result.operations.end(),
        [](const TraceOperation& left, const TraceOperation& right) {
          if (left.timestamp_ns != right.timestamp_ns)
            return left.timestamp_ns < right.timestamp_ns;
          return !left.allocate && right.allocate;
        });
    std::unordered_map<TraceAddress, std::size_t, TraceAddressHash> address_indices;
    address_indices.reserve(result.operations.size() / 2 + 1);
    for (auto& operation : result.operations) {
      const auto [it, inserted] = address_indices.try_emplace(
          operation.address, result.address_count);
      if (inserted) ++result.address_count;
      operation.allocation_index = it->second;
    }
    if (result.operations.empty() && result.error.empty())
      result.error = "trace contains no replayable allocation events";
    return result;
  }();
  return input;
}

template <typename Allocate, typename Deallocate>
void replay_trace_once(const std::vector<TraceOperation>& operations,
                       std::vector<void*>& live,
                       Allocate&& allocate, Deallocate&& deallocate) {
  for (const auto& operation : operations) {
    if (operation.allocate) {
      void* pointer = allocate(operation.size);
      if (pointer) live[operation.allocation_index] = pointer;
    } else {
      void*& pointer = live[operation.allocation_index];
      if (pointer) {
        deallocate(pointer);
        pointer = nullptr;
      }
    }
  }
  for (void*& pointer : live) {
    if (pointer) {
      deallocate(pointer);
      pointer = nullptr;
    }
  }
}

void benchmark_trace_replay_system(benchmark::State& state) {
  const auto& trace = trace_input();
  if (!trace.error.empty()) {
    state.SkipWithError(trace.error.c_str());
    return;
  }
  std::vector<void*> live(trace.address_count, nullptr);
  for (auto _ : state) {
    replay_trace_once(trace.operations, live,
        [](std::size_t size) { return std::malloc(size); },
        [](void* ptr) { std::free(ptr); });
  }
  state.SetItemsProcessed(state.iterations() *
      static_cast<int64_t>(trace.operations.size()));
  state.counters["trace_operations_per_replay"] =
      static_cast<double>(trace.operations.size());
}

void benchmark_trace_replay_harness_only(benchmark::State& state) {
  const auto& trace = trace_input();
  if (!trace.error.empty()) {
    state.SkipWithError(trace.error.c_str());
    return;
  }
  std::vector<void*> live(trace.address_count, nullptr);
  for (auto _ : state) {
    replay_trace_once(trace.operations, live,
        [](std::size_t) { return reinterpret_cast<void*>(std::uintptr_t{1}); },
        [](void*) {});
  }
  state.SetItemsProcessed(state.iterations() *
      static_cast<int64_t>(trace.operations.size()));
  state.counters["trace_operations_per_replay"] =
      static_cast<double>(trace.operations.size());
  state.counters["note"] = 1.0; // trace decoding and validation are outside timing
}

void benchmark_trace_replay_fragmentx(benchmark::State& state) {
  const auto& trace = trace_input();
  if (!trace.error.empty()) {
    state.SkipWithError(trace.error.c_str());
    return;
  }
  fragmentx::Allocator allocator;
  std::vector<void*> live(trace.address_count, nullptr);
  for (auto _ : state) {
    replay_trace_once(trace.operations, live,
        [&allocator](std::size_t size) { return allocator.allocate(size); },
        [&allocator](void* ptr) { allocator.deallocate(ptr); });
  }
  state.SetItemsProcessed(state.iterations() *
      static_cast<int64_t>(trace.operations.size()));
  state.counters["trace_operations_per_replay"] =
      static_cast<double>(trace.operations.size());
}

struct TraceBenchmarkRegistration {
  TraceBenchmarkRegistration() {
    if (std::getenv("FRAGMENTX_BENCH_TRACE")) {
      benchmark::RegisterBenchmark("benchmark_trace_replay_harness_only",
                                   benchmark_trace_replay_harness_only);
      benchmark::RegisterBenchmark("benchmark_trace_replay_system",
                                   benchmark_trace_replay_system);
      benchmark::RegisterBenchmark("benchmark_trace_replay_fragmentx",
                                   benchmark_trace_replay_fragmentx);
    }
  }
};
const TraceBenchmarkRegistration trace_benchmark_registration{};

BENCHMARK(benchmark_system_allocator)->RangeMultiplier(4)->Range(16, 4096)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_fragmentx_allocator)->RangeMultiplier(4)->Range(16, 4096)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_insert_take)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_insert)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_take)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_remove)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_lookup)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_probe_diagnostics)
    ->Arg(256)->Arg(2048)->Arg(16384)->Arg(65536);
BENCHMARK(benchmark_default_routing)->RangeMultiplier(4)->Range(16, 4096);
BENCHMARK(benchmark_policy_routing)->RangeMultiplier(16)->Range(1, 4096)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_policy_routing_known_active)->RangeMultiplier(16)->Range(1, 4096)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_adaptive_policy_routing)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_size_class_lookup)->RangeMultiplier(4)->Range(16, 4096);
BENCHMARK(benchmark_free_list_pair);
BENCHMARK(benchmark_thread_cache_pair);
BENCHMARK(benchmark_shared_lock_cycle)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_arena_manager_lookup)->RangeMultiplier(4)->Range(1, 256);
BENCHMARK(benchmark_region_bump_alloc);
BENCHMARK(benchmark_region_acquire_release);
BENCHMARK(benchmark_arena_allocate_free);
BENCHMARK(benchmark_strategy_sizes_system)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_sizes_fragmentx_default)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_sizes_adaptive)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_lifetime_system)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_lifetime_fragmentx_default)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_lifetime_policy)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_site_system)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_site_default)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_strategy_site_specialized)->Arg(0)->Arg(1)
    ->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_system_mixed_size)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_fragmentx_mixed_size)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_system_reallocate);
BENCHMARK(benchmark_fragmentx_reallocate);
BENCHMARK(benchmark_system_live_set)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_fragmentx_live_set)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_system_fragmentation);
BENCHMARK(benchmark_fragmentx_fragmentation);
BENCHMARK(benchmark_application_workload_system)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_application_workload_fragmentx)->ThreadRange(1, 8)->UseRealTime();

} // namespace

BENCHMARK_MAIN();
