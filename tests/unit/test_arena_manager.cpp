#include <gtest/gtest.h>
#include <runtime/arena_manager.hpp>

using namespace fragmentx::runtime;
using namespace fragmentx;

TEST(ArenaManagerTest, CreateAndAllocate) {
  RegionManager rm;
  ArenaManager am(rm, 4 * 1024 * 1024);

  ArenaConfig cfg;
  cfg.type = ArenaType::GeneralPurpose;
  cfg.label = "test_arena";

  uint32_t id = am.create_arena(cfg);
  EXPECT_NE(id, UINT32_MAX);

  Arena* a = am.get_arena(id);
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->id, id);

  void* p = a->allocate(64, 16);
  EXPECT_NE(p, nullptr);

  a->deallocate(p, SizeClassManager::class_index(64));

  // Should reuse same pointer
  void* recycled = a->allocate(64, 16);
  EXPECT_EQ(recycled, p);

  am.destroy_arena(id);
  EXPECT_EQ(am.get_arena(id), nullptr);
}

TEST(ArenaManagerTest, SortedLookupTracksOnlyLiveArenaIds) {
  RegionManager rm;
  ArenaManager am(rm, 4096);
  ArenaConfig cfg;
  cfg.type = ArenaType::GeneralPurpose;
  cfg.initial_size = 4096;
  const auto old_id = am.create_arena(cfg);
  ASSERT_NE(am.get_arena(old_id), nullptr);
  am.destroy_arena(old_id);
  EXPECT_EQ(am.get_arena(old_id), nullptr);

  const auto new_id = am.create_arena(cfg);
  ASSERT_NE(new_id, old_id);
  ASSERT_NE(am.get_arena(new_id), nullptr);
  EXPECT_EQ(am.count(), 1U);
  am.destroy_arena(new_id);
  EXPECT_EQ(am.count(), 0U);
  EXPECT_EQ(am.get_arena(new_id), nullptr);
}

