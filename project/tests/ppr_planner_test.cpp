#include "encoder.h"
#include "ppr_planner.h"

#include <algorithm>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using namespace ECProject;
using namespace ECProject::RepairBoost;

namespace {

void check(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

template <class Function>
void expect_invalid(Function function, const char *message) {
  try {
    function();
  } catch (const std::invalid_argument &) {
    return;
  }
  throw std::runtime_error(message);
}

NodeRepairPlanTask task_for(size_t count) {
  NodeRepairPlanTask task{};
  task.task_id = 17;
  task.stripe_id = 4;
  task.failed_block_id = 99;
  task.failed_node_id = 1000;
  task.worker_node_id = 1000;
  task.selected_parity_block_id = 98;
  for (size_t i = 0; i < count; ++i) {
    task.source_block_ids.push_back(static_cast<int>(200 + i));
    task.source_node_ids.push_back(static_cast<int>(10 + i));
    task.coefficients.push_back(static_cast<unsigned char>(1 + (i * 37) % 255));
  }
  return task;
}

bool same(const PprPlan &a, const PprPlan &b) {
  if (a.block_size != b.block_size ||
      a.destination_node_id != b.destination_node_id ||
      a.final_partial_id != b.final_partial_id ||
      a.final_owner_node_id != b.final_owner_node_id ||
      a.leaves.size() != b.leaves.size() || a.rounds.size() != b.rounds.size())
    return false;
  for (size_t i = 0; i < a.leaves.size(); ++i) {
    const auto &x = a.leaves[i];
    const auto &y = b.leaves[i];
    if (x.source_block_id != y.source_block_id ||
        x.source_node_id != y.source_node_id ||
        x.coefficient != y.coefficient || x.partial_id != y.partial_id)
      return false;
  }
  for (size_t r = 0; r < a.rounds.size(); ++r) {
    if (a.rounds[r].transfers.size() != b.rounds[r].transfers.size())
      return false;
    for (size_t i = 0; i < a.rounds[r].transfers.size(); ++i) {
      const auto &x = a.rounds[r].transfers[i];
      const auto &y = b.rounds[r].transfers[i];
      if (x.sender_node_id != y.sender_node_id ||
          x.receiver_node_id != y.receiver_node_id ||
          x.sender_partial_id != y.sender_partial_id ||
          x.receiver_partial_id != y.receiver_partial_id ||
          x.output_partial_id != y.output_partial_id)
        return false;
    }
  }
  return true;
}

void verify_plan(size_t count) {
  constexpr size_t BufferSize = 31;
  const NodeRepairPlanTask task = task_for(count);
  const PprPlan plan = build_ppr_plan(task, BufferSize);
  check(plan.leaves.size() == count, "leaf count mismatch");
  check(plan.final_owner_node_id == task.failed_node_id,
        "final owner is not destination");

  std::map<PprPartialId, std::vector<unsigned char>> values;
  std::map<PprPartialId, std::set<size_t>> dependencies;
  std::vector<unsigned char> expected(BufferSize, 0);
  std::set<PprPartialId> ids;
  for (size_t i = 0; i < count; ++i) {
    const auto &leaf = plan.leaves[i];
    check(leaf.source_block_id == task.source_block_ids[i] &&
              leaf.source_node_id == task.source_node_ids[i] &&
              leaf.coefficient == task.coefficients[i],
          "leaf input mapping mismatch");
    check(ids.insert(leaf.partial_id).second, "duplicate leaf partial id");
    std::vector<unsigned char> data(BufferSize);
    std::vector<unsigned char> partial(BufferSize);
    for (size_t byte = 0; byte < BufferSize; ++byte) {
      data[byte] = static_cast<unsigned char>((i * 53 + byte * 19 + 7) % 256);
      partial[byte] = gf_mul(leaf.coefficient, data[byte]);
      expected[byte] ^= partial[byte];
    }
    values.emplace(leaf.partial_id, std::move(partial));
    dependencies.emplace(leaf.partial_id, std::set<size_t>{i});
  }

  size_t transfer_count = 0;
  for (const auto &round : plan.rounds) {
    std::set<PprPartialId> available_before_round;
    for (const auto &entry : values)
      available_before_round.insert(entry.first);
    for (const auto &transfer : round.transfers) {
      ++transfer_count;
      check(transfer.sender_node_id != task.failed_node_id,
            "destination sends a transfer");
      check(available_before_round.count(transfer.sender_partial_id) == 1,
            "sender dependency is unavailable before round");
      check(ids.insert(transfer.output_partial_id).second,
            "duplicate output partial id");
      auto output = values.at(transfer.sender_partial_id);
      auto covered = dependencies.at(transfer.sender_partial_id);
      if (transfer.receiver_partial_id) {
        check(available_before_round.count(*transfer.receiver_partial_id) == 1,
              "receiver dependency is unavailable before round");
        const auto &receiver = values.at(*transfer.receiver_partial_id);
        const auto &receiver_covered = dependencies.at(*transfer.receiver_partial_id);
        for (size_t source : receiver_covered)
          check(covered.insert(source).second, "source covered more than once");
        for (size_t byte = 0; byte < BufferSize; ++byte)
          output[byte] ^= receiver[byte];
      }
      values.emplace(transfer.output_partial_id, std::move(output));
      dependencies.emplace(transfer.output_partial_id, std::move(covered));
    }
  }
  check(transfer_count == count, "reduction transfer count mismatch");
  check(values.at(plan.final_partial_id) == expected,
        "PPR result differs from centralized result");
  check(dependencies.at(plan.final_partial_id).size() == count,
        "final partial does not cover every source exactly once");
}

void exact_six() {
  const auto task = task_for(6);
  const auto plan = build_ppr_plan(task, 64);
  check(plan.rounds.size() == 3, "six-source round count mismatch");
  check(plan.rounds[0].transfers.size() == 3 &&
            plan.rounds[1].transfers.size() == 2 &&
            plan.rounds[2].transfers.size() == 1,
        "six-source round shape mismatch");
  const int destination = task.failed_node_id;
  const std::vector<std::vector<std::pair<int, int>>> expected{
      {{10, 11}, {12, 13}, {14, 15}},
      {{11, 13}, {15, destination}},
      {{13, destination}}};
  for (size_t round = 0; round < expected.size(); ++round)
    for (size_t i = 0; i < expected[round].size(); ++i) {
      const auto &transfer = plan.rounds[round].transfers[i];
      check(transfer.sender_node_id == expected[round][i].first &&
                transfer.receiver_node_id == expected[round][i].second,
            "six-source transfer topology mismatch");
    }
}

void invalid_inputs() {
  expect_invalid([] { build_ppr_plan(task_for(0), 8); }, "empty input accepted");
  expect_invalid([] { build_ppr_plan(task_for(97), 8); }, "too many sources accepted");
  expect_invalid([] { build_ppr_plan(task_for(1), 0); }, "zero block size accepted");
  auto task = task_for(2);
  task.source_node_ids.pop_back();
  expect_invalid([&] { build_ppr_plan(task, 8); }, "node length mismatch accepted");
  task = task_for(2);
  task.coefficients.pop_back();
  expect_invalid([&] { build_ppr_plan(task, 8); }, "coefficient length mismatch accepted");
  task = task_for(2);
  task.coefficients[0] = 0;
  expect_invalid([&] { build_ppr_plan(task, 8); }, "zero coefficient accepted");
  task = task_for(2);
  task.source_node_ids[1] = task.source_node_ids[0];
  expect_invalid([&] { build_ppr_plan(task, 8); }, "duplicate source node accepted");
  task = task_for(2);
  task.source_block_ids[0] = -1;
  expect_invalid([&] { build_ppr_plan(task, 8); }, "negative source block accepted");
  task = task_for(2);
  task.failed_node_id = -1;
  expect_invalid([&] { build_ppr_plan(task, 8); }, "negative destination accepted");
  task = task_for(2);
  task.source_node_ids[0] = task.failed_node_id;
  expect_invalid([&] { build_ppr_plan(task, 8); }, "destination source accepted");
}

} // namespace

int main() {
  try {
    for (size_t count : {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U, 12U, 24U, 96U})
      verify_plan(count);
    exact_six();
    invalid_inputs();
    const auto task = task_for(24);
    check(same(build_ppr_plan(task, 4096), build_ppr_plan(task, 4096)),
          "PPR plan is not deterministic");
    std::cout << "ppr_planner_test passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
