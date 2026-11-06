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

TEST(AllocatorTest, CacheRegistryCountsWorkerCachesAfterThreadExit) {
  Allocator alloc;
  constexpr std::size_t thread_count = 4;
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < thread_count; ++i) {
    threads.emplace_back([&alloc] {
      void* pointer = alloc.allocate(64);
      EXPECT_NE(pointer, nullptr);
      alloc.deallocate(pointer);
    });
  }
  for (auto& thread : threads) thread.join();
  EXPECT_EQ(alloc.statistics().active_thread_caches, thread_count);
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

