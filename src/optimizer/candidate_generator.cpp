#include "candidate_generator.hpp"
#include "compatibility.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>

namespace fragmentx {
namespace optimizer {

namespace {

std::size_t recommended_region_size(uint64_t peak_live_bytes,
                                    uint64_t peak_live_objects) {
  constexpr std::size_t kMinimumRegion = 64 * 1024;
  constexpr std::size_t kMaximumRegion = 64 * 1024 * 1024;
  const uint64_t observed = peak_live_bytes + peak_live_objects * 32U;
  const uint64_t doubled = observed > std::numeric_limits<uint64_t>::max() / 2
      ? std::numeric_limits<uint64_t>::max() : observed * 2;
  const uint64_t desired = std::clamp<uint64_t>(doubled, kMinimumRegion,
                                                kMaximumRegion);
  return static_cast<std::size_t>((desired + 4095U) & ~uint64_t{4095U});
}

std::vector<std::size_t> choose_adaptive_classes(const WorkloadModel& workload) {
  std::map<std::size_t, uint64_t> counts;
  for (const auto& [site, profile] : workload.sites) {
    (void)site;
    for (const auto& [size, count] : profile.size_dist.exact_counts) {
      if (size > 0 && size <= 4096) counts[static_cast<std::size_t>(size)] += count;
    }
  }
  if (counts.empty())
    return {8, 16, 24, 32, 48, 64, 96, 128, 192, 256, 384, 512,
            768, 1024, 1536, 2048, 3072, 4096};

  // Greedily add the breakpoint with the largest measured reduction in
  // requested-byte slack. The final 4096 class preserves coverage for sizes
  // not seen in the capture window.
  std::vector<std::size_t> classes{4096};
  while (classes.size() < 18) {
    long double best_saving = 0.0L;
    std::size_t best_upper = 0;
    std::size_t best_split = 0;
    for (std::size_t class_index = 0; class_index < classes.size(); ++class_index) {
      const std::size_t lower = class_index == 0 ? 0 : classes[class_index - 1];
      const std::size_t upper = classes[class_index];
      uint64_t left_count = 0;
      for (auto it = counts.upper_bound(lower); it != counts.end() && it->first < upper; ++it) {
        left_count += it->second;
        const long double saving = static_cast<long double>(left_count) *
            static_cast<long double>(upper - it->first);
        if (saving > best_saving) {
          best_saving = saving;
          best_upper = upper;
          best_split = it->first;
        }
      }
    }
    if (best_split == 0) break;
    const auto position = std::lower_bound(classes.begin(), classes.end(), best_upper);
    classes.insert(position, best_split);
  }
  return classes;
}

} // namespace

AllocationPolicy CandidateGenerator::make_baseline() {
  AllocationPolicy p;
  p.name        = "Baseline (default routing)";
  p.strategy    = "Baseline";
  p.description = "No optimization applied. All allocations use the default arena.";
  p.cost_value  = 1.0;

  PolicyArena arena;
  arena.id = 1;
  arena.config.type  = ArenaType::GeneralPurpose;
  arena.config.label = "default";
  arena.rationale    = "Default general-purpose arena.";
  p.arenas.push_back(arena);
  return p;
}

AllocationPolicy CandidateGenerator::make_lifetime_grouped(
    const std::vector<FeatureVector>& features)
{
  AllocationPolicy p;
  p.name     = "LifetimeGrouped";
  p.strategy = "LifetimeGrouped";
  p.description =
      "Groups allocation sites into short-lived, medium-lived, and long-lived arenas "
      "based on mean lifetime. Reduces lifetime-mixing fragmentation.";

  // 1: short (<1ms), 2: medium (1ms - 1s), 3: long (>1s)
  PolicyArena a1{1, {ArenaType::Region, 0, 0, 0, 0, "short-lived"}, "Short-lived bump/region arena."};
  PolicyArena a2{2, {ArenaType::GeneralPurpose, 0, 0, 0, 0, "medium-lived"}, "Medium-lived free-list arena."};
  PolicyArena a3{3, {ArenaType::LongLived, 0, 0, 0, 0, "long-lived"}, "Persistent / long-lived arena."};
  p.arenas = {a1, a2, a3};

  for (const auto& fv : features) {
    uint32_t arena_id = 2;
    if (fv.mean_lifetime < 1'000'000ULL)   arena_id = 1; // < 1ms
    else if (fv.mean_lifetime > 1'000'000'000ULL) arena_id = 3; // > 1s

    p.arena_assignments.push_back({fv.site_hash, arena_id, 0.0});
  }
  return p;
}

AllocationPolicy CandidateGenerator::make_lifetime_grouped(
    const WorkloadModel& workload) {
  AllocationPolicy policy;
  policy.name = "LifetimeGrouped";
  policy.strategy = "LifetimeGrouped";
  policy.description =
      "Separates allocation-site cohorts only when observed lifetime means "
      "have a four-fold gap; both cohorts retain individual free semantics.";

  std::vector<std::pair<double, uint64_t>> lifetimes;
  for (const auto& [site, profile] : workload.sites) {
    if (profile.lifetime.sample_count > 0 && profile.lifetime.mean_ns > 0)
      lifetimes.emplace_back(profile.lifetime.mean_ns, site);
  }
  std::sort(lifetimes.begin(), lifetimes.end());
  std::size_t split = lifetimes.size();
  double largest_gap = 4.0;
  for (std::size_t i = 1; i < lifetimes.size(); ++i) {
    const double ratio = lifetimes[i].first / lifetimes[i - 1].first;
    if (ratio > largest_gap) {
      largest_gap = ratio;
      split = i;
    }
  }

  const bool separate = split < lifetimes.size();
  const uint32_t arena_count = separate ? 2U : 1U;
  std::array<uint64_t, 2> peak_bytes{};
  std::array<uint64_t, 2> peak_objects{};
  std::unordered_map<uint64_t, uint32_t> group_by_site;
  for (std::size_t i = 0; i < lifetimes.size(); ++i)
    group_by_site[lifetimes[i].second] = separate && i >= split ? 2U : 1U;

  for (const auto& [site, profile] : workload.sites) {
    const uint32_t group = group_by_site.contains(site) ? group_by_site[site] : 1U;
    peak_bytes[group - 1] += profile.peak_live_bytes;
    peak_objects[group - 1] += profile.peak_concurrent_live;
  }

  for (uint32_t id = 1; id <= arena_count; ++id) {
    PolicyArena arena;
    arena.id = id;
    arena.config.type = ArenaType::GeneralPurpose;
    arena.config.label = separate
        ? (id == 1 ? "short-lifetime-cohort" : "long-lifetime-cohort")
        : "single-lifetime-cohort";
    arena.config.initial_size = recommended_region_size(
        peak_bytes[id - 1], peak_objects[id - 1]);
    arena.rationale = separate
        ? "Observed lifetime-gap group; retains per-object deallocation."
        : "No measured lifetime separation; avoids empty extra arenas.";
    policy.arenas.push_back(std::move(arena));
  }

  for (const auto& [site, profile] : workload.sites) {
    (void)profile;
    const auto group = group_by_site.find(site);
    const uint32_t arena_id = group == group_by_site.end() ? 1U : group->second;
    policy.arena_assignments.push_back({site, arena_id, separate ? 0.5 : 0.0});
  }
  return policy;
}

AllocationPolicy CandidateGenerator::make_compatibility_grouped(
    const std::vector<FeatureVector>& features,
    const CompatibilityWeights& weights)
{
  AllocationPolicy p;
  p.name     = "CompatibilityGrouped";
  p.strategy = "CompatibilityGrouped";
  p.description =
      "Groups allocation sites by multi-signal compatibility score. "
      "Compatible sites share arenas to improve locality and reclaimability.";

  const size_t N = features.size();
  std::vector<uint32_t> assignment(N, 0);
  uint32_t next_arena = 1;

  for (size_t i = 0; i < N; ++i) {
    if (assignment[i] != 0) continue;
    assignment[i] = next_arena++;
    for (size_t j = i + 1; j < N; ++j) {
      if (assignment[j] != 0) continue;
      auto score = CompatibilityEngine::score_pair(features[i], features[j], weights);
      if (score.can_share_arena) {
        assignment[j] = assignment[i];
      }
    }
  }

  uint32_t max_arena = assignment.empty() ? 1 : *std::max_element(assignment.begin(), assignment.end());
  for (uint32_t id = 1; id <= max_arena; ++id) {
    PolicyArena ar;
    ar.id = id;
    ar.config.type  = ArenaType::GeneralPurpose;
    ar.config.label = "compat-group-" + std::to_string(id);
    ar.rationale    = "Compatibility-grouped arena " + std::to_string(id);
    p.arenas.push_back(ar);
  }

  for (size_t i = 0; i < N; ++i) {
    p.arena_assignments.push_back({features[i].site_hash, assignment[i], 0.0});
  }
  return p;
}

AllocationPolicy CandidateGenerator::make_size_optimized(
    const std::vector<FeatureVector>& features)
{
  AllocationPolicy p;
  p.name     = "SizeClassOptimized";
  p.strategy = "SizeClassOptimized";
  p.description = "Partitions allocation sites by object size range to minimize size-class padding waste.";

  PolicyArena a1{1, {ArenaType::FixedPool, 64, 0, 0, 0, "tiny-pool"}, "Pool for small blocks <= 64B."};
  PolicyArena a2{2, {ArenaType::GeneralPurpose, 0, 0, 0, 0, "mid-range"}, "Arena for medium blocks 64B - 512B."};
  PolicyArena a3{3, {ArenaType::GeneralPurpose, 0, 0, 0, 0, "large-range"}, "Arena for large blocks > 512B."};
  p.arenas = {a1, a2, a3};

  for (const auto& fv : features) {
    uint32_t aid = 2;
    if (fv.mean_size <= 64)       aid = 1;
    else if (fv.mean_size > 512)  aid = 3;
    p.arena_assignments.push_back({fv.site_hash, aid, 0.0});
  }
  return p;
}

AllocationPolicy CandidateGenerator::make_adaptive_size_classes(
    const WorkloadModel& workload) {
  AllocationPolicy policy;
  policy.name = "AdaptiveSizeClasses";
  policy.strategy = "AdaptiveSizeClasses";
  policy.description =
      "Builds per-arena size classes by greedily splitting the observed exact "
      "request histogram to reduce measured size slack.";
  PolicyArena arena;
  arena.id = 1;
  arena.config.type = ArenaType::GeneralPurpose;
  arena.config.label = "trace-adaptive-classes";
  arena.config.size_classes = choose_adaptive_classes(workload);
  uint64_t peak_live_bytes = 0;
  uint64_t peak_live_objects = 0;
  for (const auto& [site, profile] : workload.sites) {
    (void)site;
    peak_live_bytes += profile.peak_live_bytes;
    peak_live_objects += profile.peak_concurrent_live;
  }
  arena.config.initial_size = recommended_region_size(peak_live_bytes,
                                                      peak_live_objects);
  arena.rationale = "Classes selected from exact captured request-size counts; replay validates the result.";
  policy.arenas.push_back(std::move(arena));
  policy.arena_assignments.reserve(workload.sites.size());
  for (const auto& [site, profile] : workload.sites) {
    (void)profile;
    policy.arena_assignments.push_back({site, 1, 0.5});
  }
  return policy;
}

AllocationPolicy CandidateGenerator::make_site_specialized(
    const WorkloadModel& workload) {
  AllocationPolicy policy;
  policy.name = "AllocationSiteSpecialized";
  policy.strategy = "AllocationSiteSpecialized";
  policy.description =
      "Gives dedicated arenas only to hot, single-threaded sites with stable "
      "observed request sizes; all other sites keep default routing.";

  const uint64_t min_samples = std::max<uint64_t>(
      32, workload.total_allocations / 100);
  uint32_t next_arena_id = 1;
  for (const uint64_t site : workload.sites_by_count) {
    const auto* profile = workload.site(site);
    if (!profile || profile->total_allocations < min_samples ||
        profile->thread_count != 1 || profile->size_dist.cv > 0.10) continue;
    PolicyArena arena;
    arena.id = next_arena_id++;
    arena.config.type = ArenaType::GeneralPurpose;
    arena.config.label = "site-" + std::to_string(site);
    arena.config.initial_size = recommended_region_size(
        profile->peak_live_bytes, profile->peak_concurrent_live);
    arena.rationale = "Dedicated arena for a hot, stable single-thread allocation site.";
    policy.arenas.push_back(std::move(arena));
    const double confidence = std::min(1.0,
        static_cast<double>(profile->total_allocations) / 1000.0);
    policy.arena_assignments.push_back({site, next_arena_id - 1, confidence});
    if (policy.arenas.size() == 8) break;
  }
  return policy;
}

AllocationPolicy CandidateGenerator::make_thread_affinity(
    const std::vector<FeatureVector>& features)
{
  AllocationPolicy p;
  p.name     = "ThreadAffinity";
  p.strategy = "ThreadAffinity";
  p.description = "Separates thread-private allocations into dedicated arenas to eliminate lock contention.";

  PolicyArena a1{1, {ArenaType::GeneralPurpose, 0, 0, 0, 0, "low-concurrency"}, "Single-threaded / private arena."};
  PolicyArena a2{2, {ArenaType::GeneralPurpose, 0, 0, 0, 0, "high-concurrency"}, "Shared multi-threaded arena."};
  p.arenas = {a1, a2};

  for (const auto& fv : features) {
    uint32_t aid = (fv.thread_entropy > 1.0) ? 2 : 1;
    p.arena_assignments.push_back({fv.site_hash, aid, 0.0});
  }
  return p;
}

std::vector<AllocationPolicy> CandidateGenerator::generate_all(
    const std::vector<FeatureVector>& features,
    const CompatibilityWeights& weights,
    const WorkloadModel* workload)
{
  std::vector<AllocationPolicy> list;
  if (features.empty()) {
    list.push_back(make_baseline());
    return list;
  }
  list.push_back(workload ? make_lifetime_grouped(*workload)
                          : make_lifetime_grouped(features));
  list.push_back(make_compatibility_grouped(features, weights));
  list.push_back(workload ? make_adaptive_size_classes(*workload)
                          : make_size_optimized(features));
  list.push_back(make_thread_affinity(features));
  if (workload) {
    auto site_specialized = make_site_specialized(*workload);
    if (site_specialized.is_valid()) list.push_back(std::move(site_specialized));
  }
  return list;
}

} // namespace optimizer
} // namespace fragmentx

