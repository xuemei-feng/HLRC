#include "encoder.h"
#include "ppr_double_block_plan.h"
#include "ppr_planner.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
#include <type_traits>

using namespace ECProject;
using namespace ECProject::RepairBoost;

namespace {

void require(bool condition, const char *message) {
  if (!condition) throw std::runtime_error(message);
}

template <class Function>
void require_rejected(Function function) {
  try {
    function();
  } catch (const std::invalid_argument &) {
    return;
  }
  throw std::runtime_error("expected invalid_argument");
}

using Cases = std::vector<RepairBenchmark::DoubleRepairCase>;
using EncodeFunction = void (*)(int, int, int, unsigned char **,
                                unsigned char **, int);

struct CodeSpec {
  const char *name;
  int r;
  int z;
  Cases (*cases)();
  EncodeFunction encode;
};

Cases azure_cases() {
  return RepairBenchmark::make_azure_double_block_cases(96);
}

Cases optimal_cases() {
  return RepairBenchmark::make_optimal_uneven_double_block_cases(96);
}

std::vector<int> unique_placement(int count) {
  std::vector<int> placement(count);
  for (int id = 0; id < count; ++id) placement[id] = id;
  return placement;
}

std::vector<std::vector<unsigned char>> encoded_blocks(const CodeSpec &spec,
                                                        int block_size,
                                                        unsigned seed) {
  constexpr int k = 96;
  std::vector<std::vector<unsigned char>> blocks(
      k + spec.r + spec.z, std::vector<unsigned char>(block_size));
  std::mt19937 generator(seed);
  for (int id = 0; id < k; ++id)
    for (auto &value : blocks[id])
      value = static_cast<unsigned char>(generator());

  std::vector<unsigned char *> data(k);
  std::vector<unsigned char *> parity(spec.r + spec.z);
  for (int id = 0; id < k; ++id) data[id] = blocks[id].data();
  for (int id = 0; id < spec.r + spec.z; ++id)
    parity[id] = blocks[k + id].data();
  spec.encode(k, spec.r, spec.z, data.data(), parity.data(), block_size);
  return blocks;
}

void verify_registered_cases(const CodeSpec &spec) {
  constexpr int k = 96;
  constexpr int block_size = 128;
  const auto cases = spec.cases();
  const auto placement = unique_placement(k + spec.r + spec.z);
  const auto blocks = encoded_blocks(spec, block_size, 7);

  for (const auto &repair_case : cases) {
    const auto plan = build_double_block_ppr_plan(
        spec.name, k, spec.r, spec.z, 9, block_size, placement, repair_case);
    if (repair_case.tasks.size() == 2) {
      require(plan.mode() == DoubleBlockPprExecutionMode::Independent,
              "two single tasks must remain independent");
      const auto &equations =
          std::get<DoubleBlockPprIndependentEquations>(plan.payload())
              .equations;
      for (const auto &equation : equations) {
        require(EvaluateDoubleBlockSingleOutputEquation(equation, blocks) ==
                    blocks[equation.failed_block_id],
                "independent equation recovery mismatch");
      }
    } else {
      require(plan.mode() == DoubleBlockPprExecutionMode::SharedEquation,
              "one two-output task must remain shared");
      const auto &equation =
          std::get<DoubleBlockPprSharedEquation>(plan.payload());
      const auto direct = EvaluateDoubleBlockSharedEquation(equation, blocks);
      const auto tree = EvaluateDoubleBlockSharedEquationTree(equation, blocks);
      require(direct == tree, "shared tree payload order mismatch");
      require(direct[0] == blocks[equation.failed_block_ids[0]] &&
                  direct[1] == blocks[equation.failed_block_ids[1]],
              "shared equation recovery mismatch");

      const size_t columns = equation.source_block_ids.size();
      require(equation.source_node_ids.size() == columns &&
                  equation.coefficients.size() == 2 * columns,
              "filtered shared matrix alignment mismatch");
      for (size_t column = 0; column < columns; ++column) {
        require(equation.source_node_ids[column] ==
                    placement[equation.source_block_ids[column]],
                "filtered source-node alignment mismatch");
        require(equation.coefficients[column] != 0 ||
                    equation.coefficients[columns + column] != 0,
                "all-zero shared column was not filtered");
      }
    }
  }
}

DoubleBlockPprSingleOutputEquation manual_single(
    uint64_t stripe_id, int failed_block, int failed_node, int source_block,
    int source_node, uint64_t block_size) {
  return {stripe_id, failed_block, failed_node, {source_block}, {source_node},
          {1}, block_size};
}

void verify_public_factory_validation() {
  auto first = manual_single(1, 10, 110, 1, 101, 64);
  auto second = manual_single(1, 11, 111, 2, 102, 64);

  require_rejected([&] {
    auto inconsistent = second;
    inconsistent.stripe_id = 2;
    DoubleBlockPprPlan::Independent({{first, inconsistent}});
  });
  require_rejected([&] {
    auto inconsistent = second;
    inconsistent.block_size = 32;
    DoubleBlockPprPlan::Sequential({{first, inconsistent}});
  });
  require_rejected([&] {
    auto duplicate_target = second;
    duplicate_target.failed_target_node_id = first.failed_target_node_id;
    DoubleBlockPprPlan::Independent({{first, duplicate_target}});
  });
  require_rejected([&] {
    auto source_on_other_failed_node = first;
    source_on_other_failed_node.source_node_ids[0] =
        second.failed_target_node_id;
    DoubleBlockPprPlan::Independent(
        {{source_on_other_failed_node, second}});
  });
  require_rejected([&] {
    auto first_uses_second_failed_node = first;
    first_uses_second_failed_node.source_node_ids[0] =
        second.failed_target_node_id;
    DoubleBlockPprPlan::Sequential(
        {{first_uses_second_failed_node, second}});
  });
  require_rejected([&] {
    auto second_uses_own_failed_node = second;
    second_uses_own_failed_node.source_node_ids[0] =
        second.failed_target_node_id;
    DoubleBlockPprPlan::Sequential({{first, second_uses_own_failed_node}});
  });
  require_rejected([] {
    DoubleBlockPprSharedEquation malformed{
        0, {{1, 2}}, {{11, 12}}, {3}, {13}, {1}, 8};
    DoubleBlockPprPlan::Shared(std::move(malformed));
  });
}

void verify_invalid_case_and_placement_inputs() {
  auto placement = unique_placement(107);
  const auto cases = RepairBenchmark::make_alrc_k96_double_block_cases();

  require_rejected([&] {
    auto bad = cases[1];
    bad.tasks.resize(1);
    build_double_block_ppr_plan("ALRC", 96, 3, 7, 0, 1, placement, bad);
  });
  require_rejected([&] {
    auto bad = cases[1];
    bad.tasks[1].failed_block_ids = bad.tasks[0].failed_block_ids;
    build_double_block_ppr_plan("ALRC", 96, 3, 7, 0, 1, placement, bad);
  });
  require_rejected([&] {
    RepairBenchmark::DoubleRepairCase bad{"three outputs",
                                          {{{96, 97, 98}, {0, 1}}}};
    build_double_block_ppr_plan("ALRC", 96, 3, 7, 0, 1, placement, bad);
  });
  require_rejected([&] {
    auto colocated = placement;
    colocated[0] = colocated[99];
    build_double_block_ppr_plan("ALRC", 96, 3, 7, 0, 1, colocated,
                                cases[1]);
  });
  require_rejected([&] {
    auto colocated = placement;
    colocated[0] = colocated[1];
    build_double_block_ppr_plan("ALRC", 96, 3, 7, 0, 1, colocated,
                                cases[1]);
  });
}

void verify_explicit_sequential_dependency() {
  constexpr int block_size = 128;
  const CodeSpec azure{"AzureLRC", 3, 4, azure_cases, encode_azure_lrc};
  auto placement = unique_placement(103);
  RepairBenchmark::RepairTask first{
      {96}, RepairBenchmark::inclusive_range(0, 95)};
  auto second_sources = RepairBenchmark::inclusive_range(1, 95);
  second_sources.insert(second_sources.begin(), 96);
  RepairBenchmark::RepairTask second{{97}, second_sources};

  const auto plan = build_sequential_double_block_ppr_plan(
      "AzureLRC", 96, 3, 4, 3, block_size, placement, first, second);
  const auto &stages =
      std::get<DoubleBlockPprSequentialEquations>(plan.payload()).stages;
  require(stages[0].failed_block_id == 96 && stages[1].failed_block_id == 97,
          "sequential stage order changed");
  require(std::find(stages[1].source_block_ids.begin(),
                    stages[1].source_block_ids.end(), 96) !=
              stages[1].source_block_ids.end(),
          "recovered first-stage dependency was not retained");

  auto blocks = encoded_blocks(azure, block_size, 19);
  const auto expected_first = blocks[96];
  const auto expected_second = blocks[97];
  blocks[96].assign(block_size, 0);
  blocks[97].assign(block_size, 0);
  blocks[96] = EvaluateDoubleBlockSingleOutputEquation(stages[0], blocks);
  require(blocks[96] == expected_first, "first sequential stage mismatch");
  blocks[97] = EvaluateDoubleBlockSingleOutputEquation(stages[1], blocks);
  require(blocks[97] == expected_second,
          "second sequential dependency mismatch");

  auto invalid_first = first;
  invalid_first.source_block_ids.push_back(97);
  require_rejected([&] {
    build_sequential_double_block_ppr_plan(
        "AzureLRC", 96, 3, 4, 3, block_size, placement, invalid_first,
        second);
  });
  auto invalid_second = second;
  invalid_second.source_block_ids.push_back(97);
  require_rejected([&] {
    build_sequential_double_block_ppr_plan(
        "AzureLRC", 96, 3, 4, 3, block_size, placement, first,
        invalid_second);
  });
}

void verify_odd_shared_tree() {
  DoubleBlockPprSharedEquation equation{
      5, {{3, 4}}, {{13, 14}}, {0, 1, 2}, {10, 11, 12},
      {1, 2, 3, 4, 5, 6}, 16};
  const auto plan = DoubleBlockPprPlan::Shared(equation);
  const auto &validated =
      std::get<DoubleBlockPprSharedEquation>(plan.payload());
  std::vector<std::vector<unsigned char>> blocks(
      5, std::vector<unsigned char>(16));
  for (size_t block = 0; block < 3; ++block)
    for (size_t byte = 0; byte < 16; ++byte)
      blocks[block][byte] = static_cast<unsigned char>(block * 17 + byte);
  require(EvaluateDoubleBlockSharedEquation(validated, blocks) ==
              EvaluateDoubleBlockSharedEquationTree(validated, blocks),
          "odd-source shared tree mismatch");
}

}  // namespace

int main() {
  try {
    static_assert(
        !std::is_same<DoubleBlockPprSharedEquation,
                      NodeRepairPlanTask>::value,
        "shared equation must not be a single-block task");
    static_assert(
        !std::is_constructible<DoubleBlockPprPlan::Payload,
                               NodeRepairPlanTask>::value,
        "double-block payload must reject single-block tasks");
    static_assert(
        !std::is_constructible<DoubleBlockPprPlan,
                               NodeRepairPlanTask>::value,
        "double-block plan must reject single-block tasks");

    const CodeSpec specs[] = {
        {"HLRC", 2, 8, RepairBenchmark::make_hlrc_k96_double_block_cases,
         encode_hlrc},
        {"AzureLRC", 3, 4, azure_cases, encode_azure_lrc},
        {"OptimalLRC", 3, 4, optimal_cases, encode_optimal_lrc},
        {"UniformLRC", 3, 4,
         RepairBenchmark::make_uniform_k96_double_block_cases,
         encode_uniform_lrc},
        {"NLRC", 3, 7, RepairBenchmark::make_nlrc_k96_double_block_cases,
         encode_nlrc},
        {"ALRC", 3, 7, RepairBenchmark::make_alrc_k96_double_block_cases,
         encode_alrc},
        {"OLRC", 3, 7, RepairBenchmark::make_olrc_k96_double_block_cases,
         encode_olrc},
    };
    for (const auto &spec : specs) verify_registered_cases(spec);

    verify_public_factory_validation();
    verify_invalid_case_and_placement_inputs();
    verify_explicit_sequential_dependency();
    verify_odd_shared_tree();

    std::cout << "double-block PPR plan verification passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "double-block PPR plan verification failed: " << error.what()
              << '\n';
    return 1;
  }
}
