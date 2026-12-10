/// @file policy_search.cpp
/// @brief APM candidate generation and empirical selection.

#include <fragmentx/optimizer.hpp>
#include "feature_extractor.hpp"
#include "compatibility.hpp"
#include "candidate_generator.hpp"
#include "policy_evaluator.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace fragmentx {

std::vector<FeatureVector> APMOptimizer::extract_features(const WorkloadModel& model) const {
  return optimizer::FeatureExtractor::extract(model);
}

CompatibilityScore APMOptimizer::compute_compatibility(
    const FeatureVector& a, const FeatureVector& b,
    const CompatibilityWeights& w) const noexcept {
  return optimizer::CompatibilityEngine::score_pair(a, b, w);
}

OptimizationResult APMOptimizer::optimize(
    const WorkloadModel& model, const PolicySearchConfig& config) const {
  // Kept for source compatibility. Without the ordered source trace this API
  // can propose candidates, but must not invent performance scores or select one.
  OptimizationResult result;
  const auto features = extract_features(model);
  auto candidates = optimizer::CandidateGenerator::generate_all(
      features, config.compat_weights, &model);
  if (candidates.size() > config.max_candidates)
    candidates.resize(config.max_candidates);
  for (auto& policy : candidates) {
    CandidatePolicy candidate;
    candidate.strategy_name = policy.strategy;
    candidate.policy = std::move(policy);
    candidate.evaluation.passes_constraints = false;
    candidate.evaluation.violation_reason = "Empirical trace replay required for selection";
    result.ranked_candidates.push_back(std::move(candidate));
  }
  result.candidates_evaluated = static_cast<uint32_t>(result.ranked_candidates.size());
  return result;
}

OptimizationResult APMOptimizer::optimize(const WorkloadModel& model,
    const std::string& trace_path, const PolicySearchConfig& config,
    uint32_t repetitions) const {
  OptimizationResult result;
  const auto started = std::chrono::steady_clock::now();
  const auto features = extract_features(model);
  auto candidates = optimizer::CandidateGenerator::generate_all(
      features, config.compat_weights, &model);
  if (candidates.size() > config.max_candidates) candidates.resize(config.max_candidates);

  std::string error;
  const auto system = optimizer::PolicyEvaluator::replay(
      AllocationPolicy{}, trace_path, repetitions, true, &error);
  if (!system.empirically_measured) {
    result.error_message = error.empty() ? "System allocator replay failed" : error;
    return result;
  }
  result.baseline.metrics.empirically_measured = true;
  result.baseline.metrics = system;
  result.baseline.passes_constraints = true;

  const double baseline_latency = system.latency_ns_per_operation;
  const double baseline_throughput = system.throughput_operations_per_second;
  const double baseline_memory = system.measured_internal_fragmentation;
  const double baseline_cost = config.cost_weights.alpha * (baseline_memory > 0 ? 1.0 : 0.0)
      + config.cost_weights.beta + config.cost_weights.gamma;
  const double latency_limit = baseline_latency * (1.0 + config.constraints.max_latency_increase);

  for (auto& policy : candidates) {
    CandidatePolicy candidate;
    candidate.strategy_name = policy.strategy;
    candidate.evaluation.metrics = optimizer::PolicyEvaluator::replay(
        policy, trace_path, repetitions, false, &error);
    if (!candidate.evaluation.metrics.empirically_measured) {
      candidate.evaluation.violation_reason = error.empty() ? "Candidate replay failed" : error;
      candidate.evaluation.passes_constraints = false;
      candidate.policy = std::move(policy);
      result.ranked_candidates.push_back(std::move(candidate));
      continue;
    }

    auto& metrics = candidate.evaluation.metrics;
    const double latency_ratio = baseline_latency > 0
        ? metrics.latency_ns_per_operation / baseline_latency : 1.0;
    const double throughput_penalty = baseline_throughput > 0
        ? baseline_throughput / std::max(metrics.throughput_operations_per_second, 1.0) : 1.0;
    const double memory_penalty = baseline_memory > 0
        ? metrics.measured_internal_fragmentation / baseline_memory
        : metrics.measured_internal_fragmentation;
    // All terms derive from measured replay. Ratios are bounded to prevent a
    // pathological metric from dominating the scalar ranking.
    const double metadata_ratio = metrics.peak_live_requested_bytes > 0
        ? static_cast<double>(metrics.peak_metadata_bytes) /
            static_cast<double>(metrics.peak_live_requested_bytes) : 0.0;
    metrics.cost_value = config.cost_weights.alpha * std::clamp(memory_penalty, 0.0, 10.0)
        + config.cost_weights.beta * std::clamp(latency_ratio, 0.0, 10.0)
        + config.cost_weights.gamma * std::clamp(throughput_penalty, 0.0, 10.0)
        + config.cost_weights.delta * std::clamp(metadata_ratio, 0.0, 10.0);
    candidate.evaluation.improvement_vs_baseline = baseline_cost > 0
        ? (baseline_cost - metrics.cost_value) / baseline_cost : 0.0;
    candidate.evaluation.passes_constraints = true;
    if (system.source_trace_is_multithreaded) {
      candidate.evaluation.passes_constraints = false;
      candidate.evaluation.violation_reason =
          "Source trace is multithreaded; serial replay cannot validate scheduling or contention";
    }
    if (metrics.latency_ns_per_operation > latency_limit) {
      candidate.evaluation.passes_constraints = false;
      if (candidate.evaluation.violation_reason.empty())
        candidate.evaluation.violation_reason = "Measured replay latency exceeds configured limit";
    }
    if (baseline_memory - metrics.measured_internal_fragmentation < config.constraints.min_memory_improvement) {
      candidate.evaluation.passes_constraints = false;
      candidate.evaluation.violation_reason = "Measured internal fragmentation improvement is below the configured minimum";
    }
    if (metadata_ratio > config.constraints.max_metadata_overhead) {
      candidate.evaluation.passes_constraints = false;
      candidate.evaluation.violation_reason = "Measured metadata overhead exceeds the configured limit";
    }
    if (system.source_trace_is_multithreaded) {
      candidate.evaluation.passes_constraints = false;
      candidate.evaluation.violation_reason =
          "Source trace is multithreaded; serial replay cannot validate scheduling or contention";
    }
    policy.cost_value = metrics.cost_value;
    policy.estimated_improvement = candidate.evaluation.improvement_vs_baseline;
    policy.confidence = 0.0; // No statistical confidence interval is computed yet.
    candidate.policy = std::move(policy);
    result.ranked_candidates.push_back(std::move(candidate));
  }

  std::stable_sort(result.ranked_candidates.begin(), result.ranked_candidates.end(),
      [](const CandidatePolicy& a, const CandidatePolicy& b) {
        if (a.evaluation.passes_constraints != b.evaluation.passes_constraints)
          return a.evaluation.passes_constraints;
        return a.evaluation.metrics.cost_value < b.evaluation.metrics.cost_value;
      });
  result.candidates_evaluated = static_cast<uint32_t>(result.ranked_candidates.size());
  if (!result.ranked_candidates.empty() && result.ranked_candidates.front().evaluation.passes_constraints) {
    auto& best = result.ranked_candidates.front();
    best.evaluation.improvement_vs_baseline = 1.0 - best.evaluation.metrics.cost_value;
    best.evaluation.improvement_vs_baseline = baseline_cost > 0
        ? (baseline_cost - best.evaluation.metrics.cost_value) / baseline_cost : 0.0;
    if (best.evaluation.metrics.cost_value < baseline_cost) result.best_candidate = best;
  }
  result.search_duration_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started).count());
  return result;
}
} // namespace fragmentx
