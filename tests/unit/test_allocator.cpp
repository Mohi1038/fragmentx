#include <gtest/gtest.h>
#include <array>
#include <cstring>
#include <thread>
#include <vector>
#include <atomic>
#include <fragmentx/allocator.hpp>

using namespace fragmentx;

TEST(AllocatorTest, BasicLifecycle) {
  Config cfg;
  cfg.region_size = 4 * 1024 * 1024;
  Allocator alloc(cfg);

  void* p = alloc.allocate(128);
  ASSERT_NE(p, nullptr);

  // Alignment test
  EXPECT_EQ(reinterpret_cast<uintptr_t>(p) % 16, 0u);

  std::memset(p, 0x42, 128);
  EXPECT_EQ(static_cast<uint8_t*>(p)[0], 0x42);

  const auto live_stats = alloc.statistics();
  EXPECT_EQ(live_stats.live_bytes, 128u);
  EXPECT_EQ(live_stats.reserved_bytes, 128u);

  alloc.deallocate(p);

  auto stats = alloc.statistics();
  EXPECT_EQ(stats.total_allocations, 1u);
  EXPECT_EQ(stats.total_deallocations, 1u);
  EXPECT_EQ(stats.live_bytes, 0u);
  EXPECT_EQ(stats.reserved_bytes, 0u);
}

TEST(AllocatorTest, ReportsMappedRegionCapacityAndBumpCursorSeparately) {
  Config cfg;
  cfg.region_size = 4 * 1024 * 1024;
  Allocator alloc(cfg);

  auto before = alloc.statistics();
  EXPECT_EQ(before.active_region_reserved_bytes, 6U * 1024U * 1024U);
  EXPECT_EQ(before.region_bump_used_bytes, 0U);
  EXPECT_EQ(before.live_bytes, 0U);

  void* ptr = alloc.allocate(128);
  ASSERT_NE(ptr, nullptr);
  const auto during = alloc.statistics();
  EXPECT_EQ(during.active_region_reserved_bytes, before.active_region_reserved_bytes);
  EXPECT_GE(during.region_bump_used_bytes, 128U);
  EXPECT_EQ(during.live_bytes, 128U);

  alloc.deallocate(ptr);
  const auto after = alloc.statistics();
  EXPECT_EQ(after.live_bytes, 0U);
  // Freeing an allocation does not rewind an arena's monotonic bump cursor.
  EXPECT_EQ(after.region_bump_used_bytes, during.region_bump_used_bytes);
}

TEST(AllocatorTest, SeparateInstancesDoNotReuseStaleThreadCache) {
  {
    fragmentx::Allocator first;
    void* pointer = first.allocate(64);
    ASSERT_NE(pointer, nullptr);
    first.deallocate(pointer);
  }

  {
    fragmentx::Allocator second;
    void* second_pointer = second.allocate(64);
    ASSERT_NE(second_pointer, nullptr);
    std::memset(second_pointer, 0xAB, 64);
    EXPECT_EQ(static_cast<unsigned char*>(second_pointer)[0], 0xAB);
    second.deallocate(second_pointer);
  }
}

TEST(AllocatorTest, SharedAllocatorSupportsConcurrentChurn) {
  Allocator alloc;
  constexpr std::size_t thread_count = 4;
  constexpr std::size_t operations_per_thread = 1000;
  std::atomic<bool> allocation_failed{false};
  std::vector<std::thread> threads;
  threads.reserve(thread_count);
  for (std::size_t thread = 0; thread < thread_count; ++thread) {
    threads.emplace_back([&alloc, thread, &allocation_failed] {
      for (std::size_t i = 0; i < operations_per_thread; ++i) {
        const std::size_t size = 16 + ((i + thread) % 8) * 16;
        void* pointer = alloc.allocate(size);
        if (pointer) {
          std::memset(pointer, static_cast<int>(thread), size);
          alloc.deallocate(pointer);
        } else {
          allocation_failed.store(true, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto& thread : threads) thread.join();

  const auto stats = alloc.statistics();
  EXPECT_FALSE(allocation_failed.load(std::memory_order_relaxed));
  EXPECT_EQ(stats.total_allocations, thread_count * operations_per_thread);
  EXPECT_EQ(stats.total_deallocations, thread_count * operations_per_thread);
}

TEST(AllocatorTest, DestructionAfterCrossThreadFreesHasNoOutstandingMetadata) {
  {
    Allocator allocator;
    std::array<void*, 128> pointers{};
    for (auto& pointer : pointers) {
      pointer = allocator.allocate(48);
      ASSERT_NE(pointer, nullptr);
    }
    std::thread consumer([&] {
      for (void* pointer : pointers) allocator.deallocate(pointer);
    });
    consumer.join();
    const auto stats = allocator.statistics();
    EXPECT_EQ(stats.live_bytes, 0U);
    EXPECT_EQ(stats.total_allocations, pointers.size());
    EXPECT_EQ(stats.total_deallocations, pointers.size());
  }
}

TEST(AllocatorTest, ThreadExitDrainsAndReclaimsCacheObject) {
  Allocator alloc;
  std::atomic<bool> cached{false};
  std::atomic<bool> exit_worker{false};
  std::thread worker([&] {
    void* pointer = alloc.allocate(64);
    EXPECT_NE(pointer, nullptr);
    alloc.deallocate(pointer);
    cached.store(true, std::memory_order_release);
    while (!exit_worker.load(std::memory_order_acquire))
      std::this_thread::yield();
  });

  while (!cached.load(std::memory_order_acquire)) std::this_thread::yield();
  const auto live = alloc.statistics();
  EXPECT_EQ(live.active_thread_caches, 1u);
  EXPECT_EQ(live.thread_cache_blocks, 1u);
  EXPECT_EQ(live.thread_cache_payload_bytes, 64u);
  EXPECT_GT(live.thread_cache_object_bytes, 0u);

  exit_worker.store(true, std::memory_order_release);
  worker.join();
  const auto after_exit = alloc.statistics();
  EXPECT_EQ(after_exit.active_thread_caches, 0u);
  EXPECT_EQ(after_exit.thread_cache_blocks, 0u);
  EXPECT_EQ(after_exit.thread_cache_payload_bytes, 0u);
  EXPECT_EQ(after_exit.thread_cache_object_bytes, 0u);
}

TEST(AllocatorTest, RepeatedThreadChurnDoesNotAccumulateCacheObjects) {
  Allocator alloc;
  constexpr std::size_t generations = 20;
  constexpr std::size_t threads_per_generation = 8;
  for (std::size_t generation = 0; generation < generations; ++generation) {
    std::vector<std::thread> workers;
    for (std::size_t i = 0; i < threads_per_generation; ++i) {
      workers.emplace_back([&alloc] {
        for (std::size_t j = 0; j < 32; ++j) {
          void* pointer = alloc.allocate(24 + (j % 4) * 8);
          if (pointer) alloc.deallocate(pointer);
        }
      });
    }
    for (auto& worker : workers) worker.join();
    const auto stats = alloc.statistics();
    EXPECT_EQ(stats.active_thread_caches, 0u);
    EXPECT_EQ(stats.thread_cache_blocks, 0u);
    EXPECT_EQ(stats.thread_cache_payload_bytes, 0u);
  }
}

TEST(AllocatorTest, Reallocate) {
  Config cfg;
  Allocator alloc(cfg);

  void* p = alloc.allocate(32);
  ASSERT_NE(p, nullptr);
  std::strcpy(static_cast<char*>(p), "Hello FragmentX");

  void* p2 = alloc.reallocate(p, 256);
  ASSERT_NE(p2, nullptr);
  EXPECT_STREQ(static_cast<char*>(p2), "Hello FragmentX");

  alloc.deallocate(p2);
}

TEST(AllocatorTest, ArenaExhaustionFallbackUsesSystemOwnership) {
  fragmentx::Config config;
  config.region_size = 4096;
  config.fallback_to_system = true;
  fragmentx::Allocator allocator(config);
  void* ptr = allocator.allocate(32768);
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(allocator.statistics().fallback_allocations, 1U);
  allocator.deallocate(ptr);
  EXPECT_EQ(allocator.statistics().live_bytes, 0U);
}

TEST(AllocatorTest, OverAlignedBlocksDoNotEnterIncompatibleSizeClassCaches) {
  fragmentx::Allocator allocator;
  void* over_aligned = allocator.allocate(64, 64);
  ASSERT_NE(over_aligned, nullptr);
  ASSERT_EQ(reinterpret_cast<std::uintptr_t>(over_aligned) % 64, 0U);
  allocator.deallocate(over_aligned);

  void* ordinary = allocator.allocate(64);
  ASSERT_NE(ordinary, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(ordinary) % 16, 0U);
  EXPECT_NE(ordinary, over_aligned);
  allocator.deallocate(ordinary);
}

TEST(AllocatorTest, OverAlignedAllocationSkipsMisalignedArenaFreeBlocks) {
  fragmentx::Allocator allocator;
  std::array<void*, 65> ordinary{};
  for (auto& ptr : ordinary) {
    ptr = allocator.allocate(32);
    ASSERT_NE(ptr, nullptr);
  }
  for (void* ptr : ordinary) allocator.deallocate(ptr);

  void* aligned = allocator.allocate(32, 64);
  ASSERT_NE(aligned, nullptr);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(aligned) % 64, 0U);
  allocator.deallocate(aligned);
}

TEST(AllocatorTest, OwnershipAndUsableSizeQueries) {
  fragmentx::Allocator allocator;
  void* ptr = allocator.allocate(100);
  ASSERT_NE(ptr, nullptr);

  EXPECT_TRUE(allocator.owns(ptr));
  EXPECT_GE(allocator.usable_size(ptr), 100U);

  int stack_var = 42;
  EXPECT_FALSE(allocator.owns(&stack_var));
  EXPECT_EQ(allocator.usable_size(&stack_var), 0U);
  EXPECT_FALSE(allocator.deallocate_if_owned(&stack_var));

  void* foreign = std::malloc(64);
  ASSERT_NE(foreign, nullptr);
  EXPECT_FALSE(allocator.owns(foreign));
  EXPECT_EQ(allocator.usable_size(foreign), 0U);
  EXPECT_FALSE(allocator.deallocate_if_owned(foreign));
  std::free(foreign);

  EXPECT_TRUE(allocator.deallocate_if_owned(ptr));
  EXPECT_FALSE(allocator.owns(ptr));
  EXPECT_EQ(allocator.usable_size(ptr), 0U);
}

