#include <gtest/gtest.h>

#include <fragmentx/allocator.hpp>
#include <fragmentx/trace.hpp>
#include <fragmentx/optimizer.hpp>
#include "optimizer/policy_evaluator.hpp"

#include <filesystem>
#include <memory>
#include <thread>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
std::filesystem::path make_trace() {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-policy-replay.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  EXPECT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload a{};
  a.event_id = 1; a.address = 0x1000; a.requested_size = 24;
  a.timestamp_ns = 10; a.site_hash = 0xabc; a.thread_id = 1;
  writer->write_alloc(a);
  fragmentx::AllocPayload b{};
  b.event_id = 2; b.address = 0x2000; b.requested_size = 96;
  b.timestamp_ns = 20; b.site_hash = 0xdef; b.thread_id = 1;
  writer->write_alloc(b);
  fragmentx::FreePayload f{};
  f.event_id = 3; f.address = 0x1000; f.timestamp_ns = 30; f.thread_id = 1;
  writer->write_free(f);
  f.event_id = 4; f.address = 0x2000; f.timestamp_ns = 40; f.thread_id = 1;
  writer->write_free(f);
  writer->close();
  return path;
}
std::filesystem::path make_realloc_trace(bool malformed = false) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-realloc-replay.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  EXPECT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload a{};
  a.event_id = 11; a.address = 0x3000; a.requested_size = 40;
  a.alignment = 64; a.site_hash = 0xaaa; a.thread_id = 7;
  writer->write_alloc(a);
  fragmentx::ReallocPayload r{};
  r.event_id = 12; r.old_address = 0x3000; r.new_address = 0x4000;
  r.old_size = 40; r.requested_size = 200; r.alignment = 64;
  r.site_hash = 0xbbb; r.thread_id = 7;
  r.flags = fragmentx::TRACE_REALLOC_SUCCEEDED | fragmentx::TRACE_REALLOC_OLD_FREED;
  writer->write_realloc(r);
  fragmentx::FreePayload f{};
  f.event_id = 13; f.address = malformed ? 0x5000 : 0x4000; f.thread_id = 7;
  writer->write_free(f);
  writer->close();
  return path;
}
}

TEST(PolicyReplayTest, MeasuresIdenticalTraceOnSystemAndFragmentX) {
  const auto path = make_trace();
  fragmentx::AllocationPolicy policy;
  policy.name = "replay-test";
  policy.strategy = "GeneralPurposeReplayTest";
  fragmentx::PolicyArena arena;
  arena.id = 7;
  arena.config.type = fragmentx::ArenaType::GeneralPurpose;
  arena.config.initial_size = 4 * 1024 * 1024;
  arena.config.label = "replay";
  policy.arenas.push_back(arena);
  policy.arena_assignments = {{0xabc, 7, 0.0}, {0xdef, 7, 0.0}};

  std::string error;
  const auto system = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, true, &error);
  ASSERT_TRUE(system.empirically_measured) << error;
  const auto fragmentx = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, false, &error);
  ASSERT_TRUE(fragmentx.empirically_measured) << error;
  EXPECT_EQ(system.replay_operations, 8U);
  EXPECT_EQ(fragmentx.replay_operations, 8U);
  EXPECT_EQ(system.peak_live_requested_bytes, 120U);
  EXPECT_EQ(fragmentx.peak_live_requested_bytes, 120U);
  EXPECT_GT(system.throughput_operations_per_second, 0.0);
  EXPECT_GT(fragmentx.throughput_operations_per_second, 0.0);
  EXPECT_FALSE(fragmentx.external_fragmentation_available);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, RuntimeInstallsPolicyArenasBeforeRouting) {
  fragmentx::Allocator allocator;
  fragmentx::AllocationPolicy policy;
  policy.name = "runtime-test";
  policy.strategy = "RuntimeTest";
  fragmentx::PolicyArena arena;
  arena.id = 11;
  arena.config.initial_size = 4 * 1024 * 1024;
  arena.config.label = "policy-arena";
  policy.arenas.push_back(arena);
  policy.arena_assignments.push_back({0x1234, 11, 0.0});
  ASSERT_TRUE(allocator.apply_policy(policy));
  EXPECT_EQ(allocator.statistics().active_arenas, 3U);
  void* ptr = allocator.allocate_at_site(64, 0x1234);
  ASSERT_NE(ptr, nullptr);
  allocator.deallocate(ptr);
  EXPECT_EQ(allocator.active_policy_name(), "runtime-test");
}

TEST(PolicyReplayTest, SizeClassOverrideChangesRuntimeReservation) {
  fragmentx::Allocator allocator;
  fragmentx::AllocationPolicy policy;
  policy.name = "size-override-test";
  policy.strategy = "OverrideTest";
  fragmentx::PolicyArena arena;
  arena.id = 13;
  arena.config.initial_size = 4 * 1024 * 1024;
  policy.arenas.push_back(arena);
  policy.arena_assignments.push_back({0x4567, 13, 0.0});
  policy.size_class_overrides.push_back({40, 64, 64, 13});
  ASSERT_TRUE(allocator.apply_policy(policy));
  void* ptr = allocator.allocate_at_site(48, 0x4567);
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(allocator.statistics().reserved_bytes, 64U);
  allocator.deallocate(ptr);
}

TEST(PolicyReplayTest, OptimizerEmpiricallyEvaluatesGeneratedCandidates) {
  const auto path = make_trace();
  fragmentx::WorkloadModel model;
  for (const auto site_hash : {uint64_t{0xabc}, uint64_t{0xdef}}) {
    fragmentx::AllocationSiteProfile profile;
    profile.site_hash = site_hash;
    profile.total_allocations = 1;
    profile.size_dist.mean_bytes = site_hash == 0xabc ? 24 : 96;
    profile.lifetime.mean_ns = site_hash == 0xabc ? 1000 : 100000000;
    model.sites.emplace(site_hash, profile);
  }
  fragmentx::PolicySearchConfig config;
  config.max_candidates = 4;
  fragmentx::APMOptimizer optimizer;
  const auto result = optimizer.optimize(model, path.string(), config, 1);
  ASSERT_TRUE(result.baseline.metrics.empirically_measured);
  ASSERT_EQ(result.candidates_evaluated, 4U);
  for (const auto& candidate : result.ranked_candidates)
    EXPECT_TRUE(candidate.evaluation.metrics.empirically_measured)
        << candidate.evaluation.violation_reason;
  if (result.best_candidate) {
    EXPECT_TRUE(result.best_candidate->evaluation.metrics.empirically_measured);
    EXPECT_GT(result.best_candidate->evaluation.improvement_vs_baseline, 0.0);
  }
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, PolicyRoutedAllocatorSupportsConcurrentChurn) {
  fragmentx::Allocator allocator;
  fragmentx::AllocationPolicy policy;
  policy.name = "concurrent-policy";
  policy.strategy = "ConcurrentTest";
  fragmentx::PolicyArena arena;
  arena.id = 17;
  arena.config.initial_size = 4 * 1024 * 1024;
  policy.arenas.push_back(arena);
  policy.arena_assignments.push_back({0x9876, 17, 0.0});
  ASSERT_TRUE(allocator.apply_policy(policy));

  std::atomic<bool> failed{false};
  std::vector<std::thread> threads;
  for (int thread = 0; thread < 4; ++thread) {
    threads.emplace_back([&] {
      for (int i = 0; i < 1000; ++i) {
        void* ptr = allocator.allocate_at_site(32, 0x9876);
        if (!ptr) { failed.store(true); continue; }
        allocator.deallocate(ptr);
      }
    });
  }
  for (auto& thread : threads) thread.join();
  EXPECT_FALSE(failed.load());
  const auto stats = allocator.statistics();
  EXPECT_EQ(stats.total_allocations, 4000U);
  EXPECT_EQ(stats.total_deallocations, 4000U);
  EXPECT_EQ(stats.live_bytes, 0U);
}

TEST(PolicyReplayTest, ReplaysAlignedAllocationAndReallocAsOneOperation) {
  const auto path = make_realloc_trace();
  std::string error;
  fragmentx::AllocationPolicy policy;
  policy.name = "realloc-replay";
  policy.strategy = "Baseline";
  const auto system = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, true, &error);
  ASSERT_TRUE(system.empirically_measured) << error;
  const auto fragmentx = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, false, &error);
  ASSERT_TRUE(fragmentx.empirically_measured) << error;
  EXPECT_EQ(system.replay_operations, 6U);
  EXPECT_EQ(fragmentx.replay_operations, 6U);
  EXPECT_EQ(fragmentx.provenance.throughput, fragmentx::MetricProvenance::Derived);
  EXPECT_FALSE(fragmentx.original_schedule_reproduced);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, ReplaysSuccessfulZeroSizeReallocAsARelease) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-zero-realloc.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  ASSERT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload alloc{};
  alloc.event_id = 51; alloc.address = 0xa000; alloc.requested_size = 32; alloc.thread_id = 4;
  writer->write_alloc(alloc);
  fragmentx::ReallocPayload realloc{};
  realloc.event_id = 52; realloc.old_address = alloc.address; realloc.old_size = 32;
  realloc.requested_size = 0; realloc.thread_id = 4;
  realloc.flags = fragmentx::TRACE_REALLOC_OLD_FREED;
  writer->write_realloc(realloc);
  writer->close();
  fragmentx::AllocationPolicy policy;
  policy.strategy = "Baseline";
  std::string error;
  const auto system = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, true, &error);
  ASSERT_TRUE(system.empirically_measured) << error;
  const auto fragmentx = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path.string(), 2, false, &error);
  ASSERT_TRUE(fragmentx.empirically_measured) << error;
  EXPECT_EQ(system.replay_operations, 4U);
  EXPECT_EQ(fragmentx.replay_operations, 4U);
  EXPECT_EQ(fragmentx.peak_live_requested_bytes, 32U);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, RejectsUnmatchedFreeInsteadOfDroppingIt) {
  const auto path = make_realloc_trace(true);
  std::string error;
  const auto result = fragmentx::optimizer::PolicyEvaluator::replay(
      {}, path.string(), 1, true, &error);
  EXPECT_FALSE(result.empirically_measured);
  EXPECT_NE(error.find("Unmatched free"), std::string::npos);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, RejectsCaptureSummaryWithDroppedEvents) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-dropped-replay.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  ASSERT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload a{};
  a.event_id = 21; a.address = 0x6000; a.requested_size = 8; a.thread_id = 7;
  writer->write_alloc(a);
  writer->write_capture_summary({1, 0});
  writer->close();
  std::string error;
  const auto result = fragmentx::optimizer::PolicyEvaluator::replay(
      {}, path.string(), 1, true, &error);
  EXPECT_FALSE(result.empirically_measured);
  EXPECT_NE(error.find("dropped events"), std::string::npos);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, AllowsAddressReuseAfterThePreviousObjectWasFreed) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-address-reuse.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  ASSERT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload alloc{};
  alloc.event_id = 31; alloc.address = 0x7000; alloc.requested_size = 16; alloc.thread_id = 3;
  writer->write_alloc(alloc);
  fragmentx::FreePayload free{};
  free.event_id = 32; free.address = alloc.address; free.thread_id = 3;
  writer->write_free(free);
  alloc.event_id = 33;
  writer->write_alloc(alloc);
  free.event_id = 34;
  writer->write_free(free);
  writer->close();
  std::string error;
  const auto metrics = fragmentx::optimizer::PolicyEvaluator::replay(
      {}, path.string(), 1, true, &error);
  EXPECT_TRUE(metrics.empirically_measured) << error;
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, RejectsDuplicateEventIds) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-duplicate-event-id.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  ASSERT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload first{};
  first.event_id = 41; first.address = 0x8000; first.requested_size = 8; first.thread_id = 3;
  writer->write_alloc(first);
  auto second = first;
  second.address = 0x9000;
  writer->write_alloc(second);
  fragmentx::FreePayload free{};
  free.event_id = 42; free.address = first.address; free.thread_id = 3;
  writer->write_free(free);
  free.event_id = 43; free.address = second.address;
  writer->write_free(free);
  writer->close();
  std::string error;
  const auto metrics = fragmentx::optimizer::PolicyEvaluator::replay(
      {}, path.string(), 1, true, &error);
  EXPECT_FALSE(metrics.empirically_measured);
  EXPECT_NE(error.find("Duplicate event ID"), std::string::npos);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, MarksMultithreadedSourceTraceWithoutClaimingScheduleReplay) {
  const auto path = std::filesystem::temp_directory_path() / "fragmentx-multithread-source.fxtrace";
  std::unique_ptr<fragmentx::TraceWriter> writer(fragmentx::TraceWriter::create_file_writer());
  ASSERT_TRUE(writer->open(path.string()));
  fragmentx::AllocPayload first{};
  first.event_id = 61; first.address = 0xb000; first.requested_size = 16; first.thread_id = 10;
  writer->write_alloc(first);
  auto second = first;
  second.event_id = 62; second.address = 0xc000; second.thread_id = 20;
  writer->write_alloc(second);
  fragmentx::FreePayload free{};
  free.event_id = 63; free.address = first.address; free.thread_id = first.thread_id;
  writer->write_free(free);
  free.event_id = 64; free.address = second.address; free.thread_id = second.thread_id;
  writer->write_free(free);
  writer->close();
  std::string error;
  const auto metrics = fragmentx::optimizer::PolicyEvaluator::replay(
      {}, path.string(), 1, true, &error);
  ASSERT_TRUE(metrics.empirically_measured) << error;
  EXPECT_TRUE(metrics.source_trace_is_multithreaded);
  EXPECT_FALSE(metrics.concurrent_replay);
  EXPECT_FALSE(metrics.original_schedule_reproduced);
  EXPECT_NE(metrics.fidelity_notes.find("serial"), std::string::npos);
  fragmentx::WorkloadModel model;
  fragmentx::AllocationSiteProfile profile;
  profile.site_hash = 0;
  profile.total_allocations = 2;
  profile.size_dist.mean_bytes = 16;
  model.sites.emplace(0, profile);
  fragmentx::PolicySearchConfig config;
  config.max_candidates = 1;
  const auto optimization = fragmentx::APMOptimizer{}.optimize(model, path.string(), config, 1);
  ASSERT_FALSE(optimization.ranked_candidates.empty());
  EXPECT_FALSE(optimization.best_candidate.has_value());
  EXPECT_NE(optimization.ranked_candidates.front().evaluation.violation_reason.find("multithreaded"),
            std::string::npos);
  std::filesystem::remove(path);
}

TEST(PolicyReplayTest, ReallocateAtSiteMaintainsRequestedAlignment) {
  fragmentx::Allocator allocator;
  void* original = allocator.allocate_at_site(40, 0xaaa, 64);
  ASSERT_NE(original, nullptr);
  ASSERT_EQ(reinterpret_cast<uintptr_t>(original) % 64, 0U);
  auto* bytes = static_cast<unsigned char*>(original);
  bytes[0] = 0x5a;
  void* expanded = allocator.reallocate_at_site(original, 200, 0xbbb, 64);
  ASSERT_NE(expanded, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(expanded) % 64, 0U);
  EXPECT_EQ(static_cast<unsigned char*>(expanded)[0], 0x5a);
  allocator.deallocate(expanded);
}

TEST(PolicyReplayTest, ReplacedArenaLivesUntilLastOutstandingPointerIsFreed) {
  fragmentx::Allocator allocator;
  auto make_policy = [](uint32_t arena_id, uint64_t site, const char* name) {
    fragmentx::AllocationPolicy policy;
    policy.name = name;
    policy.strategy = "ReplacementTest";
    fragmentx::PolicyArena arena;
    arena.id = arena_id;
    arena.config.initial_size = 64 * 1024;
    policy.arenas.push_back(arena);
    policy.arena_assignments.push_back({site, arena_id, 0.0});
    return policy;
  };
  ASSERT_TRUE(allocator.apply_policy(make_policy(31, 0x111, "first")));
  void* outstanding = allocator.allocate_at_site(48, 0x111);
  ASSERT_NE(outstanding, nullptr);
  ASSERT_TRUE(allocator.apply_policy(make_policy(32, 0x222, "second")));
  EXPECT_EQ(allocator.statistics().active_arenas, 4U);
  allocator.deallocate(outstanding);
  EXPECT_EQ(allocator.statistics().active_arenas, 3U);
}

TEST(PolicyReplayTest, RepeatedReplacementReclaimsUnusedPolicyArenas) {
  fragmentx::Allocator allocator;
  for (uint32_t i = 0; i < 20; ++i) {
    fragmentx::AllocationPolicy policy;
    policy.name = "replacement-" + std::to_string(i);
    policy.strategy = "ReplacementTest";
    fragmentx::PolicyArena arena;
    arena.id = 100 + i;
    arena.config.initial_size = 64 * 1024;
    policy.arenas.push_back(arena);
    policy.arena_assignments.push_back({0x333, arena.id, 0.0});
    ASSERT_TRUE(allocator.apply_policy(policy));
    EXPECT_EQ(allocator.statistics().active_arenas, 3U);
  }
}

TEST(PolicyReplayTest, ConcurrentReplacementKeepsRoutedAllocationOwnershipValid) {
  fragmentx::Allocator allocator;
  auto make_policy = [](uint32_t id) {
    fragmentx::AllocationPolicy policy;
    policy.name = "concurrent-replacement-" + std::to_string(id);
    policy.strategy = "ConcurrentReplacementTest";
    fragmentx::PolicyArena arena;
    arena.id = id;
    arena.config.initial_size = 64 * 1024;
    policy.arenas.push_back(arena);
    policy.arena_assignments.push_back({0x444, id, 0.0});
    return policy;
  };
  ASSERT_TRUE(allocator.apply_policy(make_policy(200)));
  std::atomic<bool> failed{false};
  std::thread worker([&] {
    for (int i = 0; i < 2000; ++i) {
      void* ptr = allocator.allocate_at_site(32, 0x444);
      if (!ptr) { failed.store(true); continue; }
      allocator.deallocate(ptr);
    }
  });
  for (uint32_t i = 0; i < 50; ++i)
    if (!allocator.apply_policy(make_policy(201 + i))) failed.store(true);
  worker.join();
  EXPECT_FALSE(failed.load());
  EXPECT_EQ(allocator.statistics().active_arenas, 3U);
}

TEST(PolicyReplayTest, PolicySwapsRemainSafeDuringPermanentDefaultRouteChurn) {
  fragmentx::Allocator allocator;
  fragmentx::AllocationPolicy policy;
  policy.name = "default-route-race";
  policy.strategy = "DefaultRouteRace";
  fragmentx::PolicyArena arena;
  arena.id = 991;
  arena.config.initial_size = 4 * 1024 * 1024;
  arena.config.label = "swap-arena";
  policy.arenas.push_back(arena);
  policy.arena_assignments.push_back({0x991, 991, 1.0});
  std::atomic<bool> failed{false};
  std::thread worker([&] {
    for (uint32_t i = 0; i < 10000; ++i) {
      void* ptr = allocator.allocate_at_site(48, 0xdeadbeef, 64);
      if (!ptr || reinterpret_cast<std::uintptr_t>(ptr) % 64 != 0) {
        failed.store(true, std::memory_order_relaxed);
        continue;
      }
      std::memset(ptr, static_cast<int>(i & 0xffU), 48);
      allocator.deallocate(ptr);
    }
  });
  for (uint32_t i = 0; i < 100; ++i) {
    if (!allocator.apply_policy(policy)) failed.store(true, std::memory_order_relaxed);
    allocator.clear_policy();
  }
  worker.join();
  EXPECT_FALSE(failed.load());
  EXPECT_EQ(allocator.statistics().live_bytes, 0U);
}
