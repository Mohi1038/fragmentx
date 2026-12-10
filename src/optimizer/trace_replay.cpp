#include "policy_evaluator.hpp"

#include <fragmentx/allocator.hpp>
#include <fragmentx/trace.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#  include <malloc.h>
#elif defined(__APPLE__)
#  include <malloc/malloc.h>
#elif defined(__linux__)
#  include <malloc.h>
#endif

namespace fragmentx::optimizer {
namespace {
struct TraceKey {
  uint64_t address;
  uint32_t process;
  bool operator==(const TraceKey&) const noexcept = default;
};
struct TraceKeyHash {
  std::size_t operator()(const TraceKey& key) const noexcept {
    return std::hash<uint64_t>{}(key.address ^ (uint64_t{key.process} << 32U));
  }
};
struct LiveObject {
  void* ptr;
  std::size_t requested;
  std::size_t reserved;
  std::size_t alignment;
};
struct ReplayOp { TraceRecordType type; std::vector<uint8_t> payload; };

uint32_t process_of(uint64_t thread_id, bool scoped) noexcept {
  return scoped ? static_cast<uint32_t>(thread_id >> 32U) : 0;
}
TraceKey key_for(uint64_t address, uint64_t thread_id, bool scoped) noexcept {
  return {address, process_of(thread_id, scoped)};
}
bool power_of_two(uint64_t value) noexcept {
  return value && (value & (value - 1)) == 0;
}
std::size_t usable_size(void* ptr, std::size_t requested, std::size_t alignment) noexcept {
  (void)requested;
#if defined(_WIN32)
  const auto n = alignment > alignof(std::max_align_t)
      ? ::_aligned_msize(ptr, alignment, 0) : ::_msize(ptr);
  return n > 0 ? static_cast<std::size_t>(n) : requested;
#elif defined(__APPLE__)
  (void)alignment;
  return ::malloc_size(ptr);
#elif defined(__linux__)
  (void)alignment;
  return ::malloc_usable_size(ptr);
#else
  (void)alignment;
  return requested;
#endif
}
void* system_allocate(std::size_t size, std::size_t alignment) noexcept {
  if (alignment <= alignof(std::max_align_t)) return std::malloc(size ? size : 1);
  void* ptr = nullptr;
#if defined(_WIN32)
  return ::_aligned_malloc(size ? size : 1, alignment);
#else
  if (::posix_memalign(&ptr, std::max(alignment, sizeof(void*)), size ? size : 1) != 0)
    return nullptr;
  return ptr;
#endif
}
void system_deallocate(void* ptr, std::size_t alignment) noexcept {
#if defined(_WIN32)
  if (alignment > alignof(std::max_align_t)) ::_aligned_free(ptr);
  else std::free(ptr);
#else
  (void)alignment;
  std::free(ptr);
#endif
}
void* system_reallocate(void* old_ptr, std::size_t old_size, std::size_t old_alignment,
                        std::size_t new_size, std::size_t new_alignment) noexcept {
  if (!old_ptr) return system_allocate(new_size, new_alignment);
  if (new_size == 0) { system_deallocate(old_ptr, old_alignment); return nullptr; }
  if (old_alignment <= alignof(std::max_align_t) &&
      new_alignment <= alignof(std::max_align_t))
    return std::realloc(old_ptr, new_size);
  void* replacement = system_allocate(new_size, new_alignment);
  if (!replacement) return nullptr;
  std::memcpy(replacement, old_ptr, std::min(old_size, new_size));
  system_deallocate(old_ptr, old_alignment);
  return replacement;
}

double median(std::vector<double>& values) {
  if (values.empty()) return 0.0;
  std::sort(values.begin(), values.end());
  const auto mid = values.size() / 2;
  return values.size() % 2 ? values[mid] : (values[mid - 1] + values[mid]) / 2.0;
}

bool read_and_validate(const std::string& path, std::vector<ReplayOp>& ops,
                       bool& process_scoped, bool& multithreaded,
                       std::string& error) {
  std::unique_ptr<TraceReader> reader(TraceReader::create_file_reader());
  if (!reader->open(path)) { error = reader->error(); return false; }
  const TraceHeader header = reader->header();
  process_scoped = (header.reserved[0] & TRACE_HEADER_FLAG_PROCESS_SCOPED_ADDRESSES) != 0;
  std::unordered_map<TraceKey, std::size_t, TraceKeyHash> live;
  std::unordered_set<uint64_t> event_ids;
  std::unordered_set<uint64_t> threads;
  bool has_summary = false;
  bool has_failure = false;
  bool has_drops = false;
  TraceRecordType type{};
  std::vector<uint8_t> payload;
  while (reader->next_record(type, payload)) {
    if (type == TraceRecordType::CaptureSummary) {
      CaptureSummaryPayload summary{};
      std::memcpy(&summary, payload.data(), sizeof(summary));
      has_summary = true;
      has_drops = summary.dropped_events != 0 || summary.write_failures != 0;
      continue;
    }
    if (type == TraceRecordType::SiteTable || type == TraceRecordType::Stats ||
        type == TraceRecordType::Marker) continue;
    uint64_t event_id = 0;
    uint64_t thread_id = 0;
    if (type == TraceRecordType::Alloc) {
      AllocPayload rec{};
      std::memcpy(&rec, payload.data(), std::min(payload.size(), sizeof(rec)));
      event_id = rec.event_id;
      thread_id = rec.thread_id;
      const TraceKey key = key_for(rec.address, thread_id, process_scoped);
      if (!rec.address || rec.requested_size > std::numeric_limits<std::size_t>::max()) {
        error = "Malformed successful allocation record (zero address or unrepresentable size)"; return false;
      }
      const uint64_t alignment = payload.size() == sizeof(rec) ? rec.alignment : 0;
      if (alignment && !power_of_two(alignment)) {
        error = "Allocation record has invalid alignment"; return false;
      }
      if (live.contains(key)) { error = "Allocation address reused before free/realloc"; return false; }
      live.emplace(key, static_cast<std::size_t>(rec.requested_size));
    } else if (type == TraceRecordType::Free) {
      FreePayload rec{};
      std::memcpy(&rec, payload.data(), sizeof(rec));
      event_id = rec.event_id;
      thread_id = rec.thread_id;
      const TraceKey key = key_for(rec.address, thread_id, process_scoped);
      if (!rec.address || !live.erase(key)) { error = "Unmatched free record"; return false; }
    } else if (type == TraceRecordType::Realloc) {
      ReallocPayload rec{};
      std::memcpy(&rec, payload.data(), sizeof(rec));
      event_id = rec.event_id;
      thread_id = rec.thread_id;
      const bool success = (rec.flags & TRACE_REALLOC_SUCCEEDED) != 0;
      const bool old_freed = (rec.flags & TRACE_REALLOC_OLD_FREED) != 0;
      if (rec.flags & ~(TRACE_REALLOC_SUCCEEDED | TRACE_REALLOC_OLD_FREED)) {
        error = "Realloc record has unknown flags"; return false;
      }
      if (rec.alignment && !power_of_two(rec.alignment)) {
        error = "Realloc record has invalid alignment"; return false;
      }
      if (rec.requested_size > std::numeric_limits<std::size_t>::max()) {
        error = "Realloc size is not representable on this platform"; return false;
      }
      auto old = live.end();
      if (rec.old_address) {
        old = live.find(key_for(rec.old_address, thread_id, process_scoped));
        if (old == live.end()) { error = "Realloc references an unmatched old address"; return false; }
      }
      const bool zero_size_release = rec.requested_size == 0 && rec.old_address &&
                                     !rec.new_address && old_freed && !success;
      if (success != (rec.new_address != 0) && !zero_size_release) {
        error = "Realloc success flag and returned address disagree"; return false;
      }
      if (success && rec.old_address && !old_freed) {
        error = "Successful realloc did not mark the old allocation consumed"; return false;
      }
      if (!success && old_freed && !zero_size_release) {
        error = "Failed realloc unexpectedly consumed the old allocation"; return false;
      }
      if (!success && !zero_size_release) has_failure = true;
      if (success && rec.new_address) {
        if (old != live.end()) live.erase(old);
        const TraceKey new_key = key_for(rec.new_address, thread_id, process_scoped);
        if (live.contains(new_key)) { error = "Realloc result reuses a live address"; return false; }
        live.emplace(new_key, static_cast<std::size_t>(rec.requested_size));
      } else if (zero_size_release && old != live.end()) {
        live.erase(old);
      }
    } else if (type == TraceRecordType::AllocationFailure) {
      AllocationFailurePayload rec{};
      std::memcpy(&rec, payload.data(), sizeof(rec));
      event_id = rec.event_id;
      thread_id = rec.thread_id;
      if (rec.operation != static_cast<uint8_t>(TraceRecordType::Alloc) &&
          rec.operation != static_cast<uint8_t>(TraceRecordType::Realloc)) {
        error = "Allocation failure record has an invalid operation type"; return false;
      }
      if (rec.requested_size > std::numeric_limits<std::size_t>::max()) {
        error = "Failed allocation size is not representable on this platform"; return false;
      }
      if (rec.alignment && !power_of_two(rec.alignment)) {
        error = "Failed allocation record has invalid alignment"; return false;
      }
      has_failure = true;
    } else {
      error = "Unsupported trace operation"; return false;
    }
    if (!event_ids.insert(event_id).second) { error = "Duplicate event ID"; return false; }
    threads.insert(thread_id);
    ops.push_back({type, payload});
  }
  if (!reader->error().empty()) { error = reader->error(); return false; }
  if ((header.format_version & 0xffU) >= 2 && !has_summary) {
    error = "Trace has no capture summary"; return false;
  }
  if (has_drops) { error = "Trace reports dropped events or write failures"; return false; }
  if (has_failure) {
    error = "Trace contains failed allocation operations; allocator failure behavior cannot be reproduced safely";
    return false;
  }
  if (ops.empty()) { error = "Trace contains no allocation operations"; return false; }
  multithreaded = threads.size() > 1;
  return true;
}
} // namespace

SimulatedMetrics PolicyEvaluator::replay(const AllocationPolicy& policy,
    const std::string& trace_path, uint32_t repetitions, bool system_allocator,
    std::string* error_out) {
  SimulatedMetrics result;
  std::string error;
  bool process_scoped = false;
  bool multithreaded = false;
  std::vector<ReplayOp> operations;
  if (!read_and_validate(trace_path, operations, process_scoped, multithreaded, error)) {
    if (error_out) *error_out = error;
    return result;
  }
  if (repetitions == 0) repetitions = 1;

  uint64_t max_live = 0, max_reserved = 0, max_regions = 0, max_metadata = 0;
  double max_internal_fragmentation = 0.0;
  uint64_t op_count = 0;
  std::vector<double> run_alloc_latency, run_free_latency, run_latency, run_throughput, run_elapsed;
  for (uint32_t rep = 0; rep < repetitions; ++rep) {
    std::unique_ptr<Allocator> allocator;
    if (!system_allocator) allocator = std::make_unique<Allocator>();
    if (!system_allocator && policy.strategy != "Baseline" && !allocator->apply_policy(policy)) {
      if (error_out) *error_out = "Runtime rejected candidate policy";
      return {};
    }
    std::unordered_map<TraceKey, LiveObject, TraceKeyHash> live;
    uint64_t live_requested = 0, live_reserved = 0;
    uint64_t run_alloc_ns = 0, run_free_ns = 0, run_realloc_ns = 0;
    for (const ReplayOp& op : operations) {
      const auto t0 = std::chrono::steady_clock::now();
      if (op.type == TraceRecordType::Alloc) {
        AllocPayload rec{};
        std::memcpy(&rec, op.payload.data(), std::min(op.payload.size(), sizeof(rec)));
        const std::size_t alignment = rec.alignment ? static_cast<std::size_t>(rec.alignment)
                                                    : alignof(std::max_align_t);
        if (rec.requested_size > std::numeric_limits<std::size_t>::max()) {
          error = "Trace allocation size is not representable on this platform"; break;
        }
        void* ptr = system_allocator
            ? system_allocate(static_cast<std::size_t>(rec.requested_size), alignment)
            : allocator->allocate_at_site(static_cast<std::size_t>(rec.requested_size), rec.site_hash, alignment);
        const auto t1 = std::chrono::steady_clock::now();
        run_alloc_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1-t0).count());
        if (!ptr) { error = "Allocator failed during replay of a successful allocation"; break; }
        const TraceKey key = key_for(rec.address, rec.thread_id, process_scoped);
        const std::size_t reserved = system_allocator
            ? usable_size(ptr, static_cast<std::size_t>(rec.requested_size), alignment)
            : static_cast<std::size_t>(allocator->statistics().reserved_bytes - live_reserved);
        live.emplace(key, LiveObject{ptr, static_cast<std::size_t>(rec.requested_size), reserved, alignment});
        live_requested += rec.requested_size;
        live_reserved += reserved;
        max_live = std::max(max_live, live_requested);
      } else if (op.type == TraceRecordType::Free) {
        FreePayload rec{};
        std::memcpy(&rec, op.payload.data(), sizeof(rec));
        const TraceKey key = key_for(rec.address, rec.thread_id, process_scoped);
        const auto it = live.find(key);
        if (it == live.end()) { error = "Validated free is missing its replay allocation"; break; }
        const auto object = it->second;
        if (system_allocator) system_deallocate(object.ptr, object.alignment);
        else allocator->deallocate(object.ptr);
        live_requested -= object.requested;
        live_reserved -= object.reserved;
        live.erase(it);
        const auto t1 = std::chrono::steady_clock::now();
        run_free_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1-t0).count());
      } else if (op.type == TraceRecordType::Realloc) {
        ReallocPayload rec{};
        std::memcpy(&rec, op.payload.data(), sizeof(rec));
        const bool succeeded = (rec.flags & TRACE_REALLOC_SUCCEEDED) != 0;
        const bool old_freed = (rec.flags & TRACE_REALLOC_OLD_FREED) != 0;
        const std::size_t alignment = rec.alignment ? static_cast<std::size_t>(rec.alignment)
                                                    : alignof(std::max_align_t);
        LiveObject old{nullptr, static_cast<std::size_t>(rec.old_size), 0, alignment};
        auto old_it = live.end();
        if (rec.old_address) {
          old_it = live.find(key_for(rec.old_address, rec.thread_id, process_scoped));
          if (old_it == live.end()) { error = "Validated realloc is missing its replay allocation"; break; }
          old = old_it->second;
        }
        void* replacement = nullptr;
        if (system_allocator)
          replacement = system_reallocate(old.ptr, old.requested, old.alignment,
              static_cast<std::size_t>(rec.requested_size), alignment);
        else
          replacement = allocator->reallocate_at_site(old.ptr,
              static_cast<std::size_t>(rec.requested_size), rec.site_hash, alignment);
        const auto t1 = std::chrono::steady_clock::now();
        run_realloc_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1-t0).count());
        const bool actual_success = replacement != nullptr;
        if (actual_success != succeeded) {
          error = "Replay realloc success/null result differs from captured semantics"; break;
        }
        if (old_freed && !succeeded) {
          // Successful realloc(ptr, 0) may return null while consuming old storage.
          if (!old.ptr || rec.requested_size != 0) {
            error = "Invalid zero-size realloc state"; break;
          }
          live_requested -= old.requested;
          live_reserved -= old.reserved;
          live.erase(old_it);
        } else if (succeeded) {
          if (rec.old_address) {
            live_requested -= old.requested;
            live_reserved -= old.reserved;
            live.erase(old_it);
          }
          if (replacement) {
            const TraceKey new_key = key_for(rec.new_address, rec.thread_id, process_scoped);
            const std::size_t reserved = system_allocator
                ? usable_size(replacement, static_cast<std::size_t>(rec.requested_size), alignment)
                : static_cast<std::size_t>(allocator->statistics().reserved_bytes - live_reserved);
            live.emplace(new_key, LiveObject{replacement, static_cast<std::size_t>(rec.requested_size), reserved, alignment});
            live_requested += rec.requested_size;
            live_reserved += reserved;
            max_live = std::max(max_live, live_requested);
          }
        }
      }
      if (!system_allocator) {
        const auto stats = allocator->statistics();
        max_reserved = std::max(max_reserved, stats.reserved_bytes);
        max_regions = std::max(max_regions, stats.region_bytes_total);
        max_metadata = std::max(max_metadata, stats.metadata_bytes);
      } else {
        max_reserved = std::max(max_reserved, live_reserved);
      }
      if (live_reserved >= live_requested && live_reserved > 0)
        max_internal_fragmentation = std::max(max_internal_fragmentation,
            static_cast<double>(live_reserved-live_requested)/static_cast<double>(live_reserved));
      ++op_count;
    }
    for (auto& [key, object] : live) {
      (void)key;
      if (system_allocator) system_deallocate(object.ptr, object.alignment);
      else allocator->deallocate(object.ptr);
    }
    if (!error.empty()) break;
    const double allocations = static_cast<double>(std::count_if(operations.begin(), operations.end(),
      [](const ReplayOp& op) { return op.type == TraceRecordType::Alloc; }));
    const double frees = static_cast<double>(std::count_if(operations.begin(), operations.end(),
      [](const ReplayOp& op) { return op.type == TraceRecordType::Free; }));
    const double reallocs = static_cast<double>(std::count_if(operations.begin(), operations.end(),
      [](const ReplayOp& op) { return op.type == TraceRecordType::Realloc; }));
    const double run_ops = allocations + frees + reallocs;
    const double measured_ns = static_cast<double>(run_alloc_ns + run_free_ns + run_realloc_ns);
    run_alloc_latency.push_back(allocations > 0.0 ? static_cast<double>(run_alloc_ns)/allocations : 0.0);
    run_free_latency.push_back(frees > 0.0 ? static_cast<double>(run_free_ns)/frees : 0.0);
    run_latency.push_back(run_ops > 0.0 ? measured_ns/run_ops : 0.0);
    run_throughput.push_back(measured_ns > 0.0 ? run_ops*1e9/measured_ns : 0.0);
    run_elapsed.push_back(measured_ns);
  }
  if (!error.empty()) { if (error_out) *error_out = error; return {}; }

  result.empirically_measured = true;
  result.replay_operations = op_count;
  result.elapsed_ns = static_cast<uint64_t>(median(run_elapsed));
  result.allocation_latency_ns = median(run_alloc_latency);
  result.deallocation_latency_ns = median(run_free_latency);
  result.latency_ns_per_operation = median(run_latency);
  result.throughput_operations_per_second = median(run_throughput);
  result.peak_live_requested_bytes = max_live;
  result.peak_allocator_reserved_bytes = max_reserved;
  result.peak_metadata_bytes = system_allocator ? 0 : max_metadata;
  result.measured_internal_fragmentation = max_internal_fragmentation;
  result.reserved_region_slack_bytes = max_regions > max_reserved ? max_regions-max_reserved : 0;
  result.reserved_region_slack_ratio = max_regions
      ? static_cast<double>(result.reserved_region_slack_bytes)/static_cast<double>(max_regions) : 0;
  result.external_fragmentation_available = false;
  result.source_trace_is_multithreaded = multithreaded;
  result.concurrent_replay = false;
  result.original_schedule_reproduced = false;
  result.provenance.latency = MetricProvenance::Measured;
  result.provenance.throughput = MetricProvenance::Derived;
  result.provenance.requested_live_bytes = MetricProvenance::Measured;
  result.provenance.allocator_reserved_bytes = MetricProvenance::Measured;
  result.provenance.internal_fragmentation = MetricProvenance::Derived;
  result.provenance.metadata_bytes = system_allocator
      ? MetricProvenance::Unavailable : MetricProvenance::Measured;
  result.provenance.region_reservation_slack = system_allocator
      ? MetricProvenance::Unavailable : MetricProvenance::Derived;
  result.provenance.external_fragmentation = MetricProvenance::Unavailable;
  result.provenance.thread_schedule = multithreaded
      ? MetricProvenance::Unavailable : MetricProvenance::Derived;
  result.fidelity_notes = multithreaded
      ? "Source trace contains multiple threads; replay is serial and does not recreate thread scheduling."
      : "Serial ordered replay; allocator-selected addresses differ from the capture.";
  if (error_out) error_out->clear();
  return result;
}
} // namespace fragmentx::optimizer
