#include <gtest/gtest.h>
#include <fragmentx/capture.hpp>
#include <fragmentx/trace.hpp>
#include <fragmentx/instrumentation.hpp>
#include "optimizer/policy_evaluator.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

TEST(CaptureSessionTest, SourceHooksWriteAllocationAndFreeRecords) {
  const std::string path = "test_capture_session.fxtrace";
  fragmentx::Config config;
  config.capture_output_path = path;
  fragmentx::CaptureSession session(config);
  ASSERT_TRUE(session.start());

  int token = 0;
  fragmentx::capture::hook_alloc(&token, sizeof(token), 0x1234, 7);
  fragmentx::capture::hook_free(&token, 7);
  session.stop();

  std::unique_ptr<fragmentx::TraceReader> reader(
      fragmentx::TraceReader::create_file_reader());
  ASSERT_TRUE(reader->open(path));
  int allocation_count = 0;
  reader->iterate_events([&](const fragmentx::AllocationEvent& event) {
    ++allocation_count;
    EXPECT_TRUE(event.is_freed());
    EXPECT_EQ(event.requested_size, sizeof(token));
    EXPECT_EQ(event.site_hash, 0x1234u);
    return true;
  });
  EXPECT_TRUE(reader->error().empty());
  EXPECT_EQ(allocation_count, 1);
  EXPECT_EQ(reader->events_read(), 2u);
  std::remove(path.c_str());
}

TEST(CaptureSessionTest, InstrumentedWrappersCaptureReallocAndAlignmentWithoutLoaderHooks) {
  const std::string path = "test_instrumented_capture.fxtrace";
  fragmentx::Config config;
  config.capture_output_path = path;
  fragmentx::CaptureSession session(config);
  ASSERT_TRUE(session.start());

  void* ptr = fragmentx::capture::instrumented_malloc(32);
  ASSERT_NE(ptr, nullptr);
  ptr = fragmentx::capture::instrumented_realloc(ptr, 128);
  ASSERT_NE(ptr, nullptr);
  fragmentx::capture::instrumented_free(ptr);
  void* aligned = fragmentx::capture::instrumented_aligned_alloc(64, 40);
  ASSERT_NE(aligned, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(aligned) % 64, 0U);
  fragmentx::capture::instrumented_aligned_free(aligned);
  session.stop();

  std::unique_ptr<fragmentx::TraceReader> reader(fragmentx::TraceReader::create_file_reader());
  ASSERT_TRUE(reader->open(path));
  uint32_t allocations = 0, reallocations = 0, frees = 0;
  fragmentx::TraceRecordType type{};
  std::vector<uint8_t> payload;
  while (reader->next_record(type, payload)) {
    if (type == fragmentx::TraceRecordType::Alloc) {
      ++allocations;
      fragmentx::AllocPayload record{};
      std::memcpy(&record, payload.data(), sizeof(record));
      if (record.requested_size == 40) {
        EXPECT_EQ(record.alignment, 64U);
      }
    } else if (type == fragmentx::TraceRecordType::Realloc) {
      ++reallocations;
    } else if (type == fragmentx::TraceRecordType::Free) {
      ++frees;
    }
  }
  EXPECT_TRUE(reader->error().empty()) << reader->error();
  EXPECT_EQ(allocations, 2U);
  EXPECT_EQ(reallocations, 1U);
  EXPECT_EQ(frees, 2U);
  std::remove(path.c_str());
}

TEST(CaptureSessionTest, RecordsFailuresAndReportsSeparateCaptureCounters) {
  const std::string path = "test_capture_failure.fxtrace";
  fragmentx::Config config;
  config.capture_output_path = path;
  fragmentx::CaptureSession session(config);
  ASSERT_TRUE(session.start());
  fragmentx::capture::hook_alloc(nullptr, 64, 0x55, 17, 0, 64);
  session.stop();
  const auto stats = session.statistics();
  EXPECT_EQ(stats.alloc_events_recorded, 0U);
  EXPECT_EQ(stats.allocation_failures, 1U);
  EXPECT_EQ(stats.events_dropped, 0U);
  EXPECT_EQ(stats.trace_write_failures, 0U);
  EXPECT_GT(stats.trace_bytes_written, sizeof(fragmentx::TraceHeader));
  fragmentx::AllocationPolicy policy;
  policy.strategy = "Baseline";
  std::string error;
  const auto replay = fragmentx::optimizer::PolicyEvaluator::replay(
      policy, path, 1, true, &error);
  EXPECT_FALSE(replay.empirically_measured);
  EXPECT_NE(error.find("failed allocation"), std::string::npos);
  std::remove(path.c_str());
}
