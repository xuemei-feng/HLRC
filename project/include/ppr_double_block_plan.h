#ifndef PPR_DOUBLE_BLOCK_PLAN_H
#define PPR_DOUBLE_BLOCK_PLAN_H

#include "repair_benchmark_plan.h"

#include <array>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace ECProject {
namespace RepairBoost {

enum class DoubleBlockPprExecutionMode {
  Independent,
  Sequential,
  SharedEquation
};

struct DoubleBlockPprSingleOutputEquation {
  uint64_t stripe_id;
  int failed_block_id;
  int failed_target_node_id;
  std::vector<int> source_block_ids;
  std::vector<int> source_node_ids;
  std::vector<unsigned char> coefficients;
  uint64_t block_size;
};

struct DoubleBlockPprSharedEquation {
  uint64_t stripe_id;
  std::array<int, 2> failed_block_ids;
  std::array<int, 2> failed_target_node_ids;
  std::vector<int> source_block_ids;
  std::vector<int> source_node_ids;
  std::vector<unsigned char> coefficients;
  uint64_t block_size;
};

struct DoubleBlockPprIndependentEquations {
  std::array<DoubleBlockPprSingleOutputEquation, 2> equations;
};

struct DoubleBlockPprSequentialEquations {
  std::array<DoubleBlockPprSingleOutputEquation, 2> stages;
};

class DoubleBlockPprPlan {
 public:
  using Payload = std::variant<DoubleBlockPprIndependentEquations,
                               DoubleBlockPprSequentialEquations,
                               DoubleBlockPprSharedEquation>;

  static DoubleBlockPprPlan Independent(
      std::array<DoubleBlockPprSingleOutputEquation, 2> equations);
  static DoubleBlockPprPlan Sequential(
      std::array<DoubleBlockPprSingleOutputEquation, 2> stages);
  static DoubleBlockPprPlan Shared(DoubleBlockPprSharedEquation equation);

  DoubleBlockPprExecutionMode mode() const noexcept;
  const Payload &payload() const noexcept { return payload_; }

 private:
  explicit DoubleBlockPprPlan(Payload payload) : payload_(std::move(payload)) {}

  Payload payload_;
};

DoubleBlockPprPlan build_double_block_ppr_plan(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::DoubleRepairCase &repair_case);

DoubleBlockPprPlan build_sequential_double_block_ppr_plan(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::RepairTask &first_stage,
    const RepairBenchmark::RepairTask &second_stage);

std::vector<unsigned char> EvaluateDoubleBlockSingleOutputEquation(
    const DoubleBlockPprSingleOutputEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks);

std::array<std::vector<unsigned char>, 2> EvaluateDoubleBlockSharedEquation(
    const DoubleBlockPprSharedEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks);

std::array<std::vector<unsigned char>, 2>
EvaluateDoubleBlockSharedEquationTree(
    const DoubleBlockPprSharedEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks);

}  // namespace RepairBoost
}  // namespace ECProject

#endif
