#include <benchmark/benchmark.h>

#include <fragmentx/allocator.hpp>
#include <fragmentx/trace.hpp>
#include "runtime/allocation_router.hpp"
#include "runtime/metadata_store.hpp"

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

void benchmark_default_routing(benchmark::State& state) {
  fragmentx::runtime::AllocationRouter router;
  for (auto _ : state) {
    benchmark::DoNotOptimize(router.route(
        static_cast<std::size_t>(state.range(0)), alignof(std::max_align_t), 0,
        fragmentx::LifetimeHint::Unknown));
  }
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
      benchmark::RegisterBenchmark("benchmark_trace_replay_system",
                                   benchmark_trace_replay_system);
      benchmark::RegisterBenchmark("benchmark_trace_replay_fragmentx",
                                   benchmark_trace_replay_fragmentx);
    }
  }
};
const TraceBenchmarkRegistration trace_benchmark_registration{};

BENCHMARK(benchmark_system_allocator)->RangeMultiplier(4)->Range(16, 4096);
BENCHMARK(benchmark_fragmentx_allocator)->RangeMultiplier(4)->Range(16, 4096);
BENCHMARK(benchmark_metadata_insert_take)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_metadata_lookup)->ThreadRange(1, 8)->UseRealTime();
BENCHMARK(benchmark_default_routing)->RangeMultiplier(4)->Range(16, 4096);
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
