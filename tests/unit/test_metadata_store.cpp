#include "runtime/metadata_store.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>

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

} // namespace fragmentx::runtime
