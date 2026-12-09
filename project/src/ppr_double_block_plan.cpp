#include "ppr_double_block_plan.h"

#include "encoder.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace ECProject {
namespace RepairBoost {
namespace {

void validate_base_parameters(int k, int r, int z, uint64_t block_size,
                              const std::vector<int> &block_to_node) {
  if (k <= 0 || r <= 0 || z <= 0 || block_size == 0)
    throw std::invalid_argument("invalid code parameters or block size");
  if (block_to_node.size() != static_cast<size_t>(k + r + z))
    throw std::invalid_argument("placement size must equal total block count");

  std::set<int> nodes;
  for (int node_id : block_to_node) {
    if (node_id < 0)
      throw std::invalid_argument("node IDs must be non-negative");
    if (!nodes.insert(node_id).second)
      throw std::invalid_argument("placement must map one block per node");
  }
}

void validate_ids(const std::vector<int> &ids, int block_count,
                  const char *description) {
  if (ids.empty())
    throw std::invalid_argument(std::string(description) + " must not be empty");
  std::set<int> unique_ids;
  for (int id : ids) {
    if (id < 0 || id >= block_count || !unique_ids.insert(id).second)
      throw std::invalid_argument(std::string("invalid ") + description);
  }
}

void validate_single_equation(
    const DoubleBlockPprSingleOutputEquation &equation) {
  if (equation.block_size == 0 || equation.failed_block_id < 0 ||
      equation.failed_target_node_id < 0 || equation.source_block_ids.empty() ||
      equation.source_block_ids.size() != equation.source_node_ids.size() ||
      equation.coefficients.size() != equation.source_block_ids.size())
    throw std::invalid_argument("invalid single-output equation shape");

  std::set<int> source_blocks;
  std::set<int> source_nodes;
  for (size_t i = 0; i < equation.source_block_ids.size(); ++i) {
    if (equation.source_block_ids[i] < 0 || equation.source_node_ids[i] < 0 ||
        equation.source_block_ids[i] == equation.failed_block_id ||
        equation.source_node_ids[i] == equation.failed_target_node_id ||
        !source_blocks.insert(equation.source_block_ids[i]).second ||
        !source_nodes.insert(equation.source_node_ids[i]).second)
      throw std::invalid_argument("invalid single-output equation placement");
  }
}

void validate_shared_equation(const DoubleBlockPprSharedEquation &equation) {
  if (equation.block_size == 0 || equation.failed_block_ids[0] < 0 ||
      equation.failed_block_ids[1] < 0 ||
      equation.failed_block_ids[0] == equation.failed_block_ids[1] ||
      equation.failed_target_node_ids[0] < 0 ||
      equation.failed_target_node_ids[1] < 0 ||
      equation.failed_target_node_ids[0] == equation.failed_target_node_ids[1] ||
      equation.source_block_ids.empty() ||
      equation.source_block_ids.size() != equation.source_node_ids.size() ||
      equation.coefficients.size() != 2 * equation.source_block_ids.size())
    throw std::invalid_argument("invalid shared equation shape");

  std::set<int> source_blocks;
  std::set<int> source_nodes;
  for (size_t i = 0; i < equation.source_block_ids.size(); ++i) {
    if (equation.source_block_ids[i] < 0 || equation.source_node_ids[i] < 0 ||
        equation.source_block_ids[i] == equation.failed_block_ids[0] ||
        equation.source_block_ids[i] == equation.failed_block_ids[1] ||
        equation.source_node_ids[i] == equation.failed_target_node_ids[0] ||
        equation.source_node_ids[i] == equation.failed_target_node_ids[1] ||
        !source_blocks.insert(equation.source_block_ids[i]).second ||
        !source_nodes.insert(equation.source_node_ids[i]).second)
      throw std::invalid_argument("invalid shared equation placement");
  }
}

void validate_pair_metadata(
    const std::array<DoubleBlockPprSingleOutputEquation, 2> &equations) {
  validate_single_equation(equations[0]);
  validate_single_equation(equations[1]);
  if (equations[0].stripe_id != equations[1].stripe_id ||
      equations[0].block_size != equations[1].block_size)
    throw std::invalid_argument("paired equations must share stripe and block size");
  if (equations[0].failed_block_id == equations[1].failed_block_id ||
      equations[0].failed_target_node_id == equations[1].failed_target_node_id)
    throw std::invalid_argument("paired equations must target two ordered failures");
}

std::vector<unsigned char> solve_and_filter_zero_columns(
    const std::string &code_type, int k, int r, int z,
    const std::vector<int> &failed_ids, std::vector<int> &source_ids) {
  std::vector<unsigned char> coefficients;
  if (!get_local_fill_plan(k, r, z, code_type, failed_ids, source_ids,
                           coefficients))
    throw std::invalid_argument("coefficient solve failed");

  const size_t rows = failed_ids.size();
  const size_t columns = source_ids.size();
  if (coefficients.size() != rows * columns)
    throw std::invalid_argument("coefficient matrix shape mismatch");

  std::vector<bool> keep_column(columns, false);
  for (size_t column = 0; column < columns; ++column)
    for (size_t row = 0; row < rows; ++row)
      keep_column[column] =
          keep_column[column] || coefficients[row * columns + column] != 0;

  std::vector<int> filtered_sources;
  for (size_t column = 0; column < columns; ++column)
    if (keep_column[column]) filtered_sources.push_back(source_ids[column]);
  if (filtered_sources.empty())
    throw std::invalid_argument("repair equation has no effective sources");

  std::vector<unsigned char> filtered_coefficients;
  filtered_coefficients.reserve(rows * filtered_sources.size());
  for (size_t row = 0; row < rows; ++row)
    for (size_t column = 0; column < columns; ++column)
      if (keep_column[column])
        filtered_coefficients.push_back(coefficients[row * columns + column]);

  source_ids = std::move(filtered_sources);
  return filtered_coefficients;
}

DoubleBlockPprSingleOutputEquation build_single_equation(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::RepairTask &task,
    const std::unordered_set<int> &unavailable_blocks,
    const std::unordered_set<int> &unavailable_nodes) {
  if (task.failed_block_ids.size() != 1)
    throw std::invalid_argument("single-output task must have one output");
  validate_ids(task.failed_block_ids, k + r + z, "failed IDs");
  validate_ids(task.source_block_ids, k + r + z, "source IDs");

  for (int source_id : task.source_block_ids) {
    if (unavailable_blocks.count(source_id) != 0 ||
        unavailable_nodes.count(block_to_node[source_id]) != 0)
      throw std::invalid_argument("single-output source is unavailable");
  }

  std::vector<int> source_ids = task.source_block_ids;
  std::vector<unsigned char> coefficients = solve_and_filter_zero_columns(
      code_type, k, r, z, task.failed_block_ids, source_ids);
  std::vector<int> source_nodes;
  source_nodes.reserve(source_ids.size());
  for (int source_id : source_ids)
    source_nodes.push_back(block_to_node[source_id]);

  const int failed_id = task.failed_block_ids[0];
  DoubleBlockPprSingleOutputEquation equation{
      stripe_id, failed_id, block_to_node[failed_id], std::move(source_ids),
      std::move(source_nodes), std::move(coefficients), block_size};
  validate_single_equation(equation);
  return equation;
}

DoubleBlockPprSharedEquation build_shared_equation(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::RepairTask &task,
    const std::unordered_set<int> &failed_blocks) {
  if (task.failed_block_ids.size() != 2)
    throw std::invalid_argument("shared task must have two outputs");
  validate_ids(task.failed_block_ids, k + r + z, "failed IDs");
  validate_ids(task.source_block_ids, k + r + z, "source IDs");
  for (int source_id : task.source_block_ids)
    if (failed_blocks.count(source_id) != 0)
      throw std::invalid_argument("shared source contains a failed block");

  std::vector<int> source_ids = task.source_block_ids;
  std::vector<unsigned char> coefficients = solve_and_filter_zero_columns(
      code_type, k, r, z, task.failed_block_ids, source_ids);
  std::vector<int> source_nodes;
  source_nodes.reserve(source_ids.size());
  for (int source_id : source_ids)
    source_nodes.push_back(block_to_node[source_id]);

  const std::array<int, 2> failed_ids{{task.failed_block_ids[0],
                                       task.failed_block_ids[1]}};
  DoubleBlockPprSharedEquation equation{
      stripe_id,
      failed_ids,
      {{block_to_node[failed_ids[0]], block_to_node[failed_ids[1]]}},
      std::move(source_ids),
      std::move(source_nodes),
      std::move(coefficients),
      block_size};
  validate_shared_equation(equation);
  return equation;
}

std::vector<unsigned char> evaluate_row(
    const std::vector<int> &source_ids,
    const std::vector<unsigned char> &coefficients, size_t coefficient_offset,
    uint64_t block_size,
    const std::vector<std::vector<unsigned char>> &blocks) {
  std::vector<unsigned char> output(block_size, 0);
  for (size_t column = 0; column < source_ids.size(); ++column) {
    const int source_id = source_ids[column];
    if (source_id < 0 || static_cast<size_t>(source_id) >= blocks.size() ||
        blocks[source_id].size() != block_size)
      throw std::invalid_argument("input block shape mismatch");
    for (size_t byte = 0; byte < block_size; ++byte)
      output[byte] ^=
          gf_mul(coefficients[coefficient_offset + column],
                 blocks[source_id][byte]);
  }
  return output;
}

}  // namespace

DoubleBlockPprPlan DoubleBlockPprPlan::Independent(
    std::array<DoubleBlockPprSingleOutputEquation, 2> equations) {
  validate_pair_metadata(equations);
  const std::array<int, 2> failed_nodes{{equations[0].failed_target_node_id,
                                         equations[1].failed_target_node_id}};
  for (const auto &equation : equations)
    for (int source_node : equation.source_node_ids)
      if (source_node == failed_nodes[0] || source_node == failed_nodes[1])
        throw std::invalid_argument("independent source is on a failed node");
  return DoubleBlockPprPlan(
      DoubleBlockPprIndependentEquations{std::move(equations)});
}

DoubleBlockPprPlan DoubleBlockPprPlan::Sequential(
    std::array<DoubleBlockPprSingleOutputEquation, 2> stages) {
  validate_pair_metadata(stages);
  for (int source_node : stages[0].source_node_ids)
    if (source_node == stages[0].failed_target_node_id ||
        source_node == stages[1].failed_target_node_id)
      throw std::invalid_argument("first stage source is on a failed node");
  for (int source_node : stages[1].source_node_ids)
    if (source_node == stages[1].failed_target_node_id)
      throw std::invalid_argument("second stage source is on its failed node");
  return DoubleBlockPprPlan(
      DoubleBlockPprSequentialEquations{std::move(stages)});
}

DoubleBlockPprPlan DoubleBlockPprPlan::Shared(
    DoubleBlockPprSharedEquation equation) {
  validate_shared_equation(equation);
  return DoubleBlockPprPlan(std::move(equation));
}

DoubleBlockPprExecutionMode DoubleBlockPprPlan::mode() const noexcept {
  if (std::holds_alternative<DoubleBlockPprIndependentEquations>(payload_))
    return DoubleBlockPprExecutionMode::Independent;
  if (std::holds_alternative<DoubleBlockPprSequentialEquations>(payload_))
    return DoubleBlockPprExecutionMode::Sequential;
  return DoubleBlockPprExecutionMode::SharedEquation;
}

DoubleBlockPprPlan build_double_block_ppr_plan(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::DoubleRepairCase &repair_case) {
  validate_base_parameters(k, r, z, block_size, block_to_node);

  std::unordered_set<int> failed_blocks;
  for (const auto &task : repair_case.tasks) {
    if (task.failed_block_ids.empty() || task.failed_block_ids.size() > 2)
      throw std::invalid_argument("task output count must be one or two");
    for (int failed_id : task.failed_block_ids) {
      if (failed_id < 0 || failed_id >= k + r + z ||
          !failed_blocks.insert(failed_id).second)
        throw std::invalid_argument("case failures must be unique and in range");
    }
  }
  if (failed_blocks.size() != 2)
    throw std::invalid_argument("case must cover exactly two failed blocks");

  std::unordered_set<int> failed_nodes;
  for (int failed_id : failed_blocks)
    failed_nodes.insert(block_to_node[failed_id]);

  if (repair_case.tasks.size() == 2 &&
      repair_case.tasks[0].failed_block_ids.size() == 1 &&
      repair_case.tasks[1].failed_block_ids.size() == 1) {
    return DoubleBlockPprPlan::Independent({{
        build_single_equation(code_type, k, r, z, stripe_id, block_size,
                              block_to_node, repair_case.tasks[0], failed_blocks,
                              failed_nodes),
        build_single_equation(code_type, k, r, z, stripe_id, block_size,
                              block_to_node, repair_case.tasks[1], failed_blocks,
                              failed_nodes),
    }});
  }
  if (repair_case.tasks.size() == 1 &&
      repair_case.tasks[0].failed_block_ids.size() == 2) {
    return DoubleBlockPprPlan::Shared(build_shared_equation(
        code_type, k, r, z, stripe_id, block_size, block_to_node,
        repair_case.tasks[0], failed_blocks));
  }
  throw std::invalid_argument("unsupported double-block task shape");
}

DoubleBlockPprPlan build_sequential_double_block_ppr_plan(
    const std::string &code_type, int k, int r, int z, uint64_t stripe_id,
    uint64_t block_size, const std::vector<int> &block_to_node,
    const RepairBenchmark::RepairTask &first_stage,
    const RepairBenchmark::RepairTask &second_stage) {
  validate_base_parameters(k, r, z, block_size, block_to_node);
  if (first_stage.failed_block_ids.size() != 1 ||
      second_stage.failed_block_ids.size() != 1 ||
      first_stage.failed_block_ids[0] == second_stage.failed_block_ids[0])
    throw std::invalid_argument("sequential stages must cover two failures");

  const int first_failed = first_stage.failed_block_ids[0];
  const int second_failed = second_stage.failed_block_ids[0];
  if (first_failed < 0 || first_failed >= k + r + z || second_failed < 0 ||
      second_failed >= k + r + z)
    throw std::invalid_argument("sequential failed ID is out of range");

  const std::unordered_set<int> first_unavailable_blocks{first_failed,
                                                         second_failed};
  const std::unordered_set<int> first_unavailable_nodes{
      block_to_node[first_failed], block_to_node[second_failed]};
  const std::unordered_set<int> second_unavailable_blocks{second_failed};
  const std::unordered_set<int> second_unavailable_nodes{
      block_to_node[second_failed]};

  return DoubleBlockPprPlan::Sequential({{
      build_single_equation(code_type, k, r, z, stripe_id, block_size,
                            block_to_node, first_stage,
                            first_unavailable_blocks, first_unavailable_nodes),
      build_single_equation(code_type, k, r, z, stripe_id, block_size,
                            block_to_node, second_stage,
                            second_unavailable_blocks,
                            second_unavailable_nodes),
  }});
}

std::vector<unsigned char> EvaluateDoubleBlockSingleOutputEquation(
    const DoubleBlockPprSingleOutputEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks) {
  validate_single_equation(equation);
  return evaluate_row(equation.source_block_ids, equation.coefficients, 0,
                      equation.block_size, blocks);
}

std::array<std::vector<unsigned char>, 2> EvaluateDoubleBlockSharedEquation(
    const DoubleBlockPprSharedEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks) {
  validate_shared_equation(equation);
  const size_t columns = equation.source_block_ids.size();
  return {{evaluate_row(equation.source_block_ids, equation.coefficients, 0,
                        equation.block_size, blocks),
           evaluate_row(equation.source_block_ids, equation.coefficients,
                        columns, equation.block_size, blocks)}};
}

std::array<std::vector<unsigned char>, 2>
EvaluateDoubleBlockSharedEquationTree(
    const DoubleBlockPprSharedEquation &equation,
    const std::vector<std::vector<unsigned char>> &blocks) {
  validate_shared_equation(equation);
  const size_t columns = equation.source_block_ids.size();
  std::vector<std::vector<unsigned char>> partials;
  partials.reserve(columns);

  for (size_t column = 0; column < columns; ++column) {
    const int source_id = equation.source_block_ids[column];
    if (source_id < 0 || static_cast<size_t>(source_id) >= blocks.size() ||
        blocks[source_id].size() != equation.block_size)
      throw std::invalid_argument("input block shape mismatch");

    std::vector<unsigned char> payload(2 * equation.block_size, 0);
    for (size_t byte = 0; byte < equation.block_size; ++byte) {
      payload[byte] =
          gf_mul(equation.coefficients[column], blocks[source_id][byte]);
      payload[equation.block_size + byte] = gf_mul(
          equation.coefficients[columns + column], blocks[source_id][byte]);
    }
    partials.push_back(std::move(payload));
  }

  while (partials.size() > 1) {
    std::vector<std::vector<unsigned char>> next_round;
    next_round.reserve((partials.size() + 1) / 2);
    for (size_t i = 0; i < partials.size(); i += 2) {
      if (i + 1 == partials.size()) {
        next_round.push_back(std::move(partials[i]));
        continue;
      }
      for (size_t byte = 0; byte < partials[i].size(); ++byte)
        partials[i + 1][byte] ^= partials[i][byte];
      next_round.push_back(std::move(partials[i + 1]));
    }
    partials = std::move(next_round);
  }

  return {{std::vector<unsigned char>(
               partials[0].begin(), partials[0].begin() + equation.block_size),
           std::vector<unsigned char>(
               partials[0].begin() + equation.block_size, partials[0].end())}};
}

}  // namespace RepairBoost
}  // namespace ECProject
