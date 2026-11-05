#include "policy_evaluator.hpp"

namespace fragmentx::optimizer {

SimulatedMetrics PolicyEvaluator::simulate(const AllocationPolicy&,
    const WorkloadModel&, const CostWeights&) {
  // Retained as a compatibility symbol. Summary models cannot establish
  // candidate runtime behavior; use replay() with the original ordered trace.
  return {};
}

EvaluationResult PolicyEvaluator::evaluate(const AllocationPolicy&,
    const WorkloadModel&, const CostWeights&, const PolicyConstraints&,
    double, double) {
  EvaluationResult result;
  result.passes_constraints = false;
  result.violation_reason = "Empirical ordered trace replay is required for policy evaluation";
  return result;
}

} // namespace fragmentx::optimizer
