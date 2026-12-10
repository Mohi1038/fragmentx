#include <fragmentx/allocator.hpp>
#include "optimizer/candidate_generator.hpp"

#include <algorithm>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#include <mach/mach.h>
#include <sys/resource.h>
#elif defined(__linux__)
#include <malloc.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace {
using Clock = std::chrono::steady_clock;
struct Sample { void* ptr{}; std::size_t requested{}; std::size_t usable{}; std::size_t reserved{}; };
struct WorkerSamples { std::vector<uint64_t> alloc_ns, free_ns; };
struct Totals {
  std::atomic<uint64_t> peak_live{0};
  std::atomic<uint64_t> current_reserved{0};
  std::atomic<uint64_t> peak_reserved{0};
  std::atomic<uint64_t> failures{0};
  std::atomic<uint64_t> checksum{0};
  std::atomic<uint64_t> requested_total{0};
  std::atomic<uint64_t> usable_total{0};
};

uint64_t elapsed_ns(Clock::time_point start) {
  return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-start).count());
}
void update_peak(std::atomic<uint64_t>& peak, uint64_t value) {
  uint64_t old = peak.load(std::memory_order_relaxed);
  while (old < value && !peak.compare_exchange_weak(old, value, std::memory_order_relaxed)) {}
}
uint64_t add_reserved(Totals& totals, std::size_t bytes) {
  return totals.current_reserved.fetch_add(bytes, std::memory_order_relaxed) + bytes;
}
void subtract_reserved(Totals& totals, std::size_t bytes) {
  totals.current_reserved.fetch_sub(bytes, std::memory_order_relaxed);
}
std::size_t usable_size(void* ptr) {
#if defined(__APPLE__)
  return ptr ? ::malloc_size(ptr) : 0;
#elif defined(__linux__)
  return ptr ? ::malloc_usable_size(ptr) : 0;
#else
  (void)ptr; return 0;
#endif
}
uint64_t peak_rss_bytes() {
#if defined(__APPLE__) || defined(__linux__)
  rusage usage{};
  if (::getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
  return static_cast<uint64_t>(usage.ru_maxrss);
#else
  return static_cast<uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
#else
  return 0;
#endif
}
uint64_t current_rss_bytes() {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO,
      reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS) return 0;
  return static_cast<uint64_t>(info.resident_size);
#elif defined(__linux__)
  std::ifstream statm("/proc/self/statm");
  uint64_t virtual_pages = 0, resident_pages = 0;
  if (!(statm >> virtual_pages >> resident_pages)) return 0;
  (void)virtual_pages;
  const long page_size = ::sysconf(_SC_PAGESIZE);
  return page_size > 0 ? resident_pages * static_cast<uint64_t>(page_size) : 0;
#else
  return 0;
#endif
}
std::size_t size_for(const std::string& scenario, uint64_t index, uint64_t phase) {
  static constexpr std::size_t mixed[] = {16,24,32,48,64,96,128,192,256,384,512,768,1024,1536,2048,4093,5000,8192};
  if (scenario == "phase") {
    if (phase % 3 == 0) return 16 + static_cast<std::size_t>(index % 49);
    if (phase % 3 == 1) return 512 + static_cast<std::size_t>((index * 37) % 3585);
    return 4097 + static_cast<std::size_t>((index * 127) % 28672);
  }
  if (scenario == "mixed" || scenario == "cross_thread")
    return mixed[(index * 17 + (index >> 2)) % (sizeof(mixed)/sizeof(mixed[0]))];
  if (scenario == "lifetimes")
    return (index % 4 == 0) ? 1024 + static_cast<std::size_t>((index * 19) % 7168)
                            : 24 + static_cast<std::size_t>((index * 31) % 480);
  if (scenario == "bursty") return (phase % 4 == 0)
      ? 64 + static_cast<std::size_t>((index * 23) % 4032)
      : 32 + static_cast<std::size_t>((index * 7) % 256);
  return 32 + static_cast<std::size_t>((index * 73 + index * index * 3) % 512);
}
std::size_t class_capacity(std::size_t size, const std::vector<std::size_t>& custom) {
  if (!custom.empty()) {
    const auto found = std::lower_bound(custom.begin(), custom.end(), size);
    if (found != custom.end()) return *found;
  }
  static constexpr std::size_t classes[] = {8,16,24,32,48,64,96,128,192,256,384,512,768,1024,1536,2048,3072,4096};
  for (std::size_t bucket : classes) if (size <= bucket) return bucket;
  return size;
}

struct Backend {
  bool fragmentx;
  bool policy;
  fragmentx::Allocator* allocator;
  void* allocate(std::size_t size, uint64_t site) {
    return fragmentx ? allocator->allocate_at_site(size, site) : std::malloc(size);
  }
  void deallocate(void* ptr) { if (fragmentx) allocator->deallocate(ptr); else std::free(ptr); }
};

fragmentx::AllocationPolicy make_policy(const std::string& scenario,
    std::size_t threads, uint64_t ops, uint64_t seed) {
  fragmentx::WorkloadModel model;
  for (uint64_t site : {uint64_t{0xF001}, uint64_t{0xF002}}) {
    fragmentx::AllocationSiteProfile profile;
    profile.site_hash = site;
    profile.thread_count = static_cast<uint32_t>(threads);
    for (std::size_t t = 0; t < threads; ++t) {
      uint64_t state = seed ^ (0x9e3779b97f4a7c15ULL * (t + 1));
      for (uint64_t i = 0; i < ops; ++i) {
        if (scenario == "mixed") { state ^= state << 13; state ^= state >> 7; state ^= state << 17; }
        const uint64_t phase = i / std::max<uint64_t>(1, ops / 12);
        const std::size_t size = size_for(scenario, scenario == "mixed" ? state : i+t*ops, phase);
        const uint64_t allocation_site = scenario == "lifetimes"
            ? ((scenario == "lifetimes" && ((i + t * ops) % 4 == 0)) ? uint64_t{0xF002} : uint64_t{0xF001})
            : (size <= 256 ? uint64_t{0xF001} : uint64_t{0xF002});
        if (allocation_site != site) continue;
        ++profile.size_dist.exact_counts[size];
        profile.total_bytes += size;
      }
    }
    profile.total_allocations = 0;
    for (const auto& [size, count] : profile.size_dist.exact_counts) {
      profile.total_allocations += count;
      profile.size_dist.min_bytes = profile.size_dist.min_bytes == 0 ? size : std::min<uint64_t>(profile.size_dist.min_bytes, size);
      profile.size_dist.max_bytes = std::max<uint64_t>(profile.size_dist.max_bytes, size);
    }
    const uint64_t live_limit = scenario == "lifetimes"
        ? (site == 0xF002 ? (ops + 3) / 4 : 4) :
        (scenario == "bursty" ? 2048 : (scenario == "cross_thread" ? 256 :
         (scenario == "thread_lifecycle" || scenario == "churn" ? 1 : 128)));
    const uint64_t mean_size = profile.total_allocations
        ? profile.total_bytes / profile.total_allocations : 0;
    profile.peak_live_bytes = mean_size * live_limit * threads;
    profile.peak_concurrent_live = live_limit * threads;
    model.total_allocations += profile.total_allocations;
    model.sites.emplace(site, std::move(profile));
    model.sites_by_count.push_back(site);
  }
  auto policy = fragmentx::optimizer::CandidateGenerator::make_adaptive_size_classes(model);
  policy.name = "captured-distribution-adaptive-classes";
  policy.description = "Existing adaptive-class generator, supplied with the exact deterministic workload request histogram";
  return policy;
}

uint64_t quantile(std::vector<uint64_t>& values, double q) {
  if (values.empty()) return 0;
  const auto index = static_cast<std::size_t>(std::ceil(q * static_cast<double>(values.size()))) - 1;
  std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index), values.end());
  return values[index];
}
void append_samples(WorkerSamples& dst, WorkerSamples&& src) {
  dst.alloc_ns.insert(dst.alloc_ns.end(), src.alloc_ns.begin(), src.alloc_ns.end());
  dst.free_ns.insert(dst.free_ns.end(), src.free_ns.begin(), src.free_ns.end());
}

int run(int argc, char** argv) {
  if (argc < 6) {
    std::cerr << "usage: fragmentx_real_workload <backend:system|default|policy> <scenario:churn|mixed|lifetimes|cross_thread|bursty|phase|thread_lifecycle> <threads> <operations_per_thread> <seed>\n";
    return 2;
  }
  const std::string backend_name(argv[1]), scenario(argv[2]);
  const bool use_fragmentx = backend_name != "system";
  const bool policy_enabled = backend_name == "policy";
  const auto threads = static_cast<std::size_t>(std::stoul(argv[3]));
  const uint64_t ops = std::stoull(argv[4]);
  uint64_t rng_seed = std::stoull(argv[5]);
  if (!threads || !ops || (scenario == "cross_thread" && threads < 2)) return 2;

  std::unique_ptr<fragmentx::Allocator> allocator;
  std::vector<std::size_t> policy_classes;
  if (use_fragmentx) {
    allocator = std::make_unique<fragmentx::Allocator>();
    if (policy_enabled) {
      const auto policy = make_policy(scenario, threads, ops, rng_seed);
      policy_classes = policy.arenas.front().config.size_classes;
      if (!allocator->apply_policy(policy)) { std::cerr << "policy installation failed\n"; return 3; }
    }
  }
  Backend backend{use_fragmentx, policy_enabled, allocator.get()};
  Totals totals;
  std::vector<WorkerSamples> samples(threads);
  const auto workload_start = Clock::now();
  std::atomic<uint64_t> current_live{0};

  auto alloc_item = [&](uint64_t index, uint64_t phase, WorkerSamples& out) {
    const std::size_t size = size_for(scenario, index, phase);
    const auto start = Clock::now();
    const uint64_t site = scenario == "lifetimes"
        ? ((index % 4 == 0) ? uint64_t{0xF002} : uint64_t{0xF001})
        : (size <= 256 ? uint64_t{0xF001} : uint64_t{0xF002});
    void* ptr = backend.allocate(size, site);
    out.alloc_ns.push_back(elapsed_ns(start));
    if (!ptr) { totals.failures.fetch_add(1, std::memory_order_relaxed); return Sample{}; }
    const std::size_t usable = use_fragmentx ? class_capacity(size, policy_classes) : usable_size(ptr);
    auto* bytes = static_cast<unsigned char*>(ptr);
    bytes[0] = static_cast<unsigned char>(index & 0xffU);
    bytes[size - 1] = static_cast<unsigned char>((index >> 8) & 0xffU);
    totals.checksum.fetch_add(bytes[0] + bytes[size - 1], std::memory_order_relaxed);
    const uint64_t now_live = current_live.fetch_add(size, std::memory_order_relaxed) + size;
    update_peak(totals.peak_live, now_live);
    const uint64_t reserved_live = add_reserved(totals, usable);
    update_peak(totals.peak_reserved, reserved_live);
    totals.requested_total.fetch_add(size, std::memory_order_relaxed);
    totals.usable_total.fetch_add(usable, std::memory_order_relaxed);
    return Sample{ptr, size, usable, usable};
  };
  auto free_item = [&](Sample& item, WorkerSamples& out) {
    if (!item.ptr) return;
    const auto start = Clock::now();
    backend.deallocate(item.ptr);
    out.free_ns.push_back(elapsed_ns(start));
    current_live.fetch_sub(item.requested, std::memory_order_relaxed);
    subtract_reserved(totals, item.reserved);
    item.ptr = nullptr;
  };

  if (scenario == "cross_thread") {
    constexpr uint64_t batch = 256;
    const uint64_t rounds = std::max<uint64_t>(1, ops / batch);
    std::barrier sync(static_cast<std::ptrdiff_t>(threads));
    std::vector<std::vector<Sample>> produced(threads, std::vector<Sample>(batch));
    std::vector<std::thread> workers;
    for (std::size_t t = 0; t < threads; ++t) workers.emplace_back([&, t] {
      auto& out = samples[t];
      out.alloc_ns.reserve(static_cast<std::size_t>(rounds * batch));
      out.free_ns.reserve(static_cast<std::size_t>(rounds * batch));
      for (uint64_t round = 0; round < rounds; ++round) {
        for (uint64_t i = 0; i < batch; ++i)
          produced[t][i] = alloc_item(round * batch + i + t * 13, round, out);
        sync.arrive_and_wait();
        auto& foreign = produced[(t + threads - 1) % threads];
        for (auto& item : foreign) free_item(item, out);
        sync.arrive_and_wait();
      }
    });
    for (auto& worker : workers) worker.join();
  } else if (scenario == "thread_lifecycle") {
    constexpr uint64_t lifecycle_rounds = 4;
    for (uint64_t round = 0; round < lifecycle_rounds; ++round) {
      std::vector<std::thread> workers;
      for (std::size_t t = 0; t < threads; ++t) workers.emplace_back([&, t] {
        auto& out = samples[t];
        for (uint64_t i = 0; i < ops; ++i) {
          Sample item = alloc_item(i + t * 101, round, out);
          free_item(item, out);
        }
      });
      for (auto& worker : workers) worker.join();
    }
  } else {
    std::vector<std::thread> workers;
    for (std::size_t t = 0; t < threads; ++t) workers.emplace_back([&, t] {
      auto& out = samples[t];
      out.alloc_ns.reserve(static_cast<std::size_t>(ops * 2));
      out.free_ns.reserve(static_cast<std::size_t>(ops * 2));
      std::vector<Sample> live, short_lived, long_lived;
      const std::size_t live_limit = scenario == "lifetimes" ? 512 :
          (scenario == "bursty" ? 2048 : 128);
      live.reserve(live_limit);
      uint64_t state = rng_seed ^ (0x9e3779b97f4a7c15ULL * (t + 1));
      for (uint64_t i = 0; i < ops; ++i) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const uint64_t phase = i / std::max<uint64_t>(1, ops / 12);
        if (scenario == "bursty" && phase % 4 == 3) {
          for (std::size_t j = 0; j < live.size(); ++j)
            if (j % 10 != 0) free_item(live[j], out);
          std::erase_if(live, [](const Sample& item) { return item.ptr == nullptr; });
        }
        const uint64_t index = scenario == "mixed" ? state : i + t * ops;
        Sample allocated = alloc_item(index, phase, out);
        if (scenario == "lifetimes") {
          if (index % 4 == 0) long_lived.push_back(allocated);
          else {
            short_lived.push_back(allocated);
            if (short_lived.size() > 4) {
              free_item(short_lived.front(), out);
              short_lived.erase(short_lived.begin());
            }
          }
          continue;
        }
        live.push_back(allocated);
        if (live.size() > live_limit) {
          const std::size_t victim = scenario == "lifetimes" ? live.size() - live_limit - 1 : 0;
          free_item(live[victim], out);
          if (victim == 0) live.erase(live.begin());
        }
      }
      for (auto& item : live) free_item(item, out);
      for (auto& item : short_lived) free_item(item, out);
      for (auto& item : long_lived) free_item(item, out);
    });
    for (auto& worker : workers) worker.join();
  }

  const uint64_t duration = elapsed_ns(workload_start);
  uint64_t operations = 0;
  WorkerSamples merged;
  for (auto& worker : samples) {
    operations += static_cast<uint64_t>(worker.alloc_ns.size() + worker.free_ns.size());
    append_samples(merged, std::move(worker));
  }
  const uint64_t alloc_p50 = quantile(merged.alloc_ns, .50);
  const uint64_t alloc_p95 = quantile(merged.alloc_ns, .95);
  const uint64_t alloc_p99 = quantile(merged.alloc_ns, .99);
  const uint64_t free_p50 = quantile(merged.free_ns, .50);
  const uint64_t free_p95 = quantile(merged.free_ns, .95);
  const uint64_t free_p99 = quantile(merged.free_ns, .99);
  fragmentx::AllocatorStatistics stats{};
  if (allocator) stats = allocator->statistics();
  const uint64_t rss_before_allocator_destroy = current_rss_bytes();
  const uint64_t mapped_bytes_unmapped_at_destroy = allocator ? stats.region_bytes_total : 0;
  allocator.reset();
  const uint64_t rss_after_allocator_destroy = current_rss_bytes();
  const uint64_t requested_sum = totals.requested_total.load();
  const uint64_t usable_sum = totals.usable_total.load();
  // Per-request usable sizes were sampled directly at allocation time for libc.
  // FragmentX capacity and metadata totals come from its allocator snapshot.
  for (const auto& worker : samples) { (void)worker; }
  std::cout << "{\"backend\":\"" << backend_name << "\",\"scenario\":\"" << scenario
    << "\",\"threads\":" << threads << ",\"ops_per_thread\":" << ops
    << ",\"operations\":" << operations << ",\"duration_ns\":" << duration
    << ",\"throughput_ops_s\":" << (duration ? static_cast<double>(operations) * 1e9 / static_cast<double>(duration) : 0.0)
    << ",\"alloc_p50_ns\":" << alloc_p50 << ",\"alloc_p95_ns\":" << alloc_p95 << ",\"alloc_p99_ns\":" << alloc_p99
    << ",\"free_p50_ns\":" << free_p50 << ",\"free_p95_ns\":" << free_p95 << ",\"free_p99_ns\":" << free_p99
    << ",\"peak_live_requested_bytes\":" << totals.peak_live.load()
    << ",\"peak_live_reserved_bytes_derived\":" << totals.peak_reserved.load()
    << ",\"peak_rss_bytes_measured\":" << peak_rss_bytes()
    << ",\"current_rss_before_allocator_destroy_bytes_measured\":" << (use_fragmentx ? std::to_string(rss_before_allocator_destroy) : "null")
    << ",\"current_rss_after_allocator_destroy_bytes_measured\":" << (use_fragmentx ? std::to_string(rss_after_allocator_destroy) : "null")
    << ",\"rss_drop_during_allocator_destroy_bytes_measured\":" << (use_fragmentx ? std::to_string(rss_before_allocator_destroy > rss_after_allocator_destroy ? rss_before_allocator_destroy-rss_after_allocator_destroy : 0) : "null")
    << ",\"fragmentx_policy_enabled\":" << (policy_enabled ? "true" : "false")
    << ",\"fragmentx_live_requested_bytes\":" << stats.live_bytes
    << ",\"fragmentx_live_reserved_bytes\":" << stats.reserved_bytes
    << ",\"fragmentx_region_reserved_bytes\":" << stats.region_bytes_total
    << ",\"fragmentx_region_mapped_bytes_unmapped_at_destroy\":" << (use_fragmentx ? std::to_string(mapped_bytes_unmapped_at_destroy) : "null")
    << ",\"fragmentx_region_committed_bytes\":" << stats.region_bytes_committed
    << ",\"fragmentx_metadata_bytes_reported\":" << stats.metadata_bytes
    << ",\"fragmentx_free_list_bytes_reported\":null"
    << ",\"fragmentx_registered_thread_cache_objects_measured\":" << (use_fragmentx ? std::to_string(stats.active_thread_caches) : "null")
    << ",\"fragmentx_thread_cache_blocks_measured_after_workers_exit\":" << (use_fragmentx ? std::to_string(stats.thread_cache_blocks) : "null")
    << ",\"fragmentx_thread_cache_payload_bytes_measured_after_workers_exit\":" << (use_fragmentx ? std::to_string(stats.thread_cache_payload_bytes) : "null")
    << ",\"fragmentx_thread_cache_object_bytes_measured_after_workers_exit\":" << (use_fragmentx ? std::to_string(stats.thread_cache_object_bytes) : "null")
    << ",\"fragmentx_regions_released\":" << stats.regions_released
    << ",\"system_usable_bytes_sampled\":" << usable_sum
    << ",\"requested_bytes_sampled\":" << requested_sum
    << ",\"aggregate_internal_slack_ratio_measured_or_derived\":" << (usable_sum ? static_cast<double>(usable_sum-requested_sum)/static_cast<double>(usable_sum) : 0.0)
    << ",\"allocation_failures\":" << totals.failures.load()
    << ",\"checksum\":" << totals.checksum.load()
    << ",\"fragmentx_cache_bound_bytes_per_thread_estimate\":" << (use_fragmentx ? (8ULL * 18ULL * 8ULL * 4096ULL + 18ULL * 64ULL * 4096ULL) : 0ULL)
    << "}\n";
  return totals.failures.load() ? 4 : 0;
}
} // namespace

int main(int argc, char** argv) { return run(argc, argv); }
