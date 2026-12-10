#include "runtime/metadata_store.hpp"

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace fragmentx::runtime {

TEST(MetadataStoreTest, LookupReturnsIndependentRecordCopy) {
  MetadataStore store(8);
  auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x10000));
  AllocationRecord record;
  record.ptr = ptr;
  record.requested_size = 123;
  store.insert(ptr, record);

  const auto found = store.lookup(ptr);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->requested_size, 123U);
  EXPECT_TRUE(store.remove(ptr));
  EXPECT_EQ(found->requested_size, 123U);
  EXPECT_FALSE(store.lookup(ptr).has_value());
}

TEST(MetadataStoreTest, TakeReturnsRecordAndRemovesItAtomically) {
  MetadataStore store(8);
  auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x20000));
  AllocationRecord record;
  record.ptr = ptr;
  record.allocated_size = 256;
  store.insert(ptr, record);

  const auto taken = store.take(ptr);
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(taken->allocated_size, 256U);
  EXPECT_FALSE(store.take(ptr).has_value());
  EXPECT_EQ(store.size(), 0U);
}

TEST(MetadataStoreTest, UpdatingAndReusingTombstonesPreservesLiveCount) {
  MetadataStore store(8);
  auto* first = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x30000));
  auto* second = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x30001));
  AllocationRecord record;
  record.ptr = first;
  record.requested_size = 64;
  store.insert(first, record);
  record.ptr = second;
  store.insert(second, record);
  EXPECT_TRUE(store.remove(first));
  record.requested_size = 128;
  store.insert(second, record);
  ASSERT_EQ(store.size(), 1U);
  const auto found = store.lookup(second);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->requested_size, 128U);
}

TEST(MetadataStoreTest, GrowsAndRetainsAllRecords) {
  MetadataStore store(8);
  constexpr std::size_t count = 512;
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x40000 + i * 16));
    AllocationRecord record;
    record.ptr = ptr;
    record.requested_size = i + 1;
    store.insert(ptr, record);
  }
  ASSERT_EQ(store.size(), count);
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x40000 + i * 16));
    const auto found = store.lookup(ptr);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->requested_size, i + 1);
  }
}

TEST(MetadataStoreTest, DefaultCapacityGrowsForLargerLiveSets) {
  MetadataStore store;
  constexpr std::size_t count = 20000;
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x5000000 + i * 16));
    AllocationRecord record;
    record.ptr = ptr;
    record.requested_size = i + 1;
    store.insert(ptr, record);
  }
  EXPECT_EQ(store.size(), count);
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(
        0x5000000 + i * 16));
    const auto found = store.lookup(ptr);
    ASSERT_TRUE(found.has_value());
    EXPECT_EQ(found->requested_size, i + 1);
  }
  EXPECT_GT(store.memory_usage_bytes(), sizeof(store));
}

TEST(MetadataStoreTest, CompactsTombstoneHeavyShardWithoutGrowing) {
  MetadataStore store(1);
  AllocationRecord record;
  std::array<void*, 9> pointers{};
  for (std::size_t i = 0; i < pointers.size(); ++i) {
    pointers[i] = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x80000 + i * 16));
    record.ptr = pointers[i];
    store.insert(pointers[i], record);
  }
  for (void* ptr : pointers) EXPECT_TRUE(store.take(ptr).has_value());
  const auto before = store.probe_diagnostics();
  ASSERT_EQ(before.live_entries, 0U);
  ASSERT_EQ(before.tombstones, pointers.size());

  auto* replacement = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0x90000));
  record.ptr = replacement;
  store.insert(replacement, record);
  const auto after = store.probe_diagnostics();
  EXPECT_EQ(after.table_slots, before.table_slots);
  EXPECT_EQ(after.live_entries, 1U);
  EXPECT_EQ(after.tombstones, 0U);
  EXPECT_GE(after.successful_probe_p95, 1U);
}

TEST(MetadataStoreTest, ReusedAddressReceivesFreshRecord) {
  MetadataStore store(64);
  auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xA0000));
  AllocationRecord first;
  first.ptr = ptr;
  first.requested_size = 32;
  store.insert(ptr, first);
  ASSERT_TRUE(store.take(ptr).has_value());

  AllocationRecord second;
  second.ptr = ptr;
  second.requested_size = 96;
  second.alignment = 64;
  store.insert(ptr, second);
  const auto found = store.lookup(ptr);
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(found->requested_size, 96U);
  EXPECT_EQ(found->alignment, 64U);
  EXPECT_EQ(store.size(), 1U);
}

TEST(MetadataStoreTest, ReportsMultipleShardsAndHandlesHashCollisions) {
  MetadataStore store(4096);
  AllocationRecord record;
  constexpr std::size_t count = 4096;
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xB0000 + i * 16));
    record.ptr = ptr;
    record.requested_size = i + 1;
    store.insert(ptr, record);
  }
  const auto diagnostics = store.probe_diagnostics();
  EXPECT_GT(diagnostics.shard_count, 1U);
  EXPECT_EQ(diagnostics.live_entries, count);
  EXPECT_GT(diagnostics.successful_probe_max, 1U);
  for (std::size_t i = 0; i < count; ++i) {
    auto* ptr = reinterpret_cast<void*>(static_cast<std::uintptr_t>(0xB0000 + i * 16));
    ASSERT_TRUE(store.take(ptr).has_value());
  }
  EXPECT_EQ(store.size(), 0U);
}

TEST(MetadataStoreTest, SupportsConcurrentInsertLookupAndCrossThreadTake) {
  MetadataStore store(8192);
  constexpr std::size_t thread_count = 8;
  constexpr std::size_t entries_per_thread = 1000;
  std::atomic<bool> failed{false};
  std::vector<std::thread> workers;
  workers.reserve(thread_count);
  for (std::size_t worker = 0; worker < thread_count; ++worker) {
    workers.emplace_back([&, worker] {
      const std::uintptr_t base = 0x1000000 + worker * entries_per_thread * 16;
      for (std::size_t i = 0; i < entries_per_thread; ++i) {
        void* ptr = reinterpret_cast<void*>(base + i * 16);
        AllocationRecord record;
        record.ptr = ptr;
        record.requested_size = worker * entries_per_thread + i + 1;
        store.insert(ptr, record);
        const auto found = store.lookup(ptr);
        if (!found || found->requested_size != record.requested_size)
          failed.store(true, std::memory_order_relaxed);
      }
    });
  }
  for (auto& worker : workers) worker.join();
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  EXPECT_EQ(store.size(), thread_count * entries_per_thread);

  // A distinct consumer performs the ownership transfer for all producer records.
  std::thread consumer([&] {
    for (std::size_t worker = 0; worker < thread_count; ++worker) {
      const std::uintptr_t base = 0x1000000 + worker * entries_per_thread * 16;
      for (std::size_t i = 0; i < entries_per_thread; ++i) {
        void* ptr = reinterpret_cast<void*>(base + i * 16);
        if (!store.take(ptr)) failed.store(true, std::memory_order_relaxed);
      }
    }
  });
  consumer.join();
  EXPECT_FALSE(failed.load(std::memory_order_relaxed));
  EXPECT_EQ(store.size(), 0U);
}

} // namespace fragmentx::runtime
