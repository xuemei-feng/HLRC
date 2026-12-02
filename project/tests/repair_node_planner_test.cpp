#include "encoder.h"
#include "repair_node_planner.h"

#include <algorithm>
#include <iostream>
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

template <class Exception, class Function>
void expect_throw(Function function, const std::string &fragment,
                  const char *message) {
  try {
    function();
  } catch (const Exception &error) {
    if (std::string(error.what()).find(fragment) != std::string::npos)
      return;
    throw std::runtime_error(std::string(message) +
                             ": wrong message: " + error.what());
  }
  throw std::runtime_error(message);
}

std::vector<int> nodes(int count) {
  std::vector<int> result;
  for (int node = 0; node < count; ++node)
    result.push_back(node);
  return result;
}

StripePlacement placement(int stripe_id, int k, int r, int z,
                          uint64_t block_size, int node_count) {
  StripePlacement stripe{stripe_id, k, r, z, block_size, {}};
  for (int block_id = 0; block_id < k + r + z; ++block_id)
    stripe.block_to_node.push_back((stripe_id + block_id) % node_count);
  return stripe;
}

bool same(const NodeRepairPlan &left, const NodeRepairPlan &right) {
  if (left.tasks.size() != right.tasks.size() ||
      left.node_loads.size() != right.node_loads.size())
    return false;
  for (size_t i = 0; i < left.tasks.size(); ++i) {
    const auto &a = left.tasks[i];
    const auto &b = right.tasks[i];
    if (a.task_id != b.task_id || a.stripe_id != b.stripe_id ||
        a.failed_block_id != b.failed_block_id ||
        a.failed_node_id != b.failed_node_id ||
        a.worker_node_id != b.worker_node_id ||
        a.selected_parity_block_id != b.selected_parity_block_id ||
        a.source_block_ids != b.source_block_ids ||
        a.source_node_ids != b.source_node_ids)
      return false;
  }
  for (const auto &[node, load] : left.node_loads) {
    const auto found = right.node_loads.find(node);
    if (found == right.node_loads.end() ||
        load.upload_bytes != found->second.upload_bytes ||
        load.download_bytes != found->second.download_bytes ||
        load.assigned_tasks != found->second.assigned_tasks)
      return false;
  }
  return true;
}

void verify_task_recovery(const StripePlacement &stripe,
                          const NodeRepairPlanTask &task, int failed_node) {
  SingleBlockRecoveryPlan expected;
  check(get_min_single_block_recovery_plan(stripe.k, stripe.r, stripe.z, "OLRC",
                                           task.failed_block_id,
                                           {task.failed_block_id}, expected),
        "single-block planning failed in test");
  check(task.source_block_ids == expected.source_block_ids,
        "source blocks differ from single-block planner");
  check(task.selected_parity_block_id == expected.selected_parity_block_id,
        "selected parity differs from single-block planner");
  check(task.source_node_ids.size() == task.source_block_ids.size(),
        "source mapping size mismatch");
  for (size_t i = 0; i < task.source_block_ids.size(); ++i) {
    check(
        task.source_node_ids[i] ==
            stripe.block_to_node[static_cast<size_t>(task.source_block_ids[i])],
        "source node mapping mismatch");
    check(task.source_node_ids[i] != failed_node,
          "source mapped to failed node");
  }
}

void baseline() {
  constexpr int NodeCount = 106;
  constexpr int FailedNode = 105;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 7, BlockSize, NodeCount));

  const auto first =
      build_node_repair_plan("OLRC", stripes, FailedNode, nodes(NodeCount));
  const auto second =
      build_node_repair_plan("OLRC", stripes, FailedNode, nodes(NodeCount));
  check(first.tasks.size() == 30, "baseline task count mismatch");
  check(same(first, second), "node repair plan is not deterministic");
  std::set<int> workers;
  for (size_t i = 0; i < first.tasks.size(); ++i) {
    const auto &task = first.tasks[i];
    check(task.task_id == i, "task id does not follow input order");
    check(task.stripe_id == static_cast<int>(i), "stripe order changed");
    check(task.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "failed block formula mismatch");
    check(task.failed_node_id == FailedNode, "failed node mismatch");
    check(task.worker_node_id != FailedNode, "failed node selected as worker");
    workers.insert(task.worker_node_id);
    verify_task_recovery(stripes[i], task, FailedNode);
  }
  check(first.node_loads.at(FailedNode).download_bytes == 30 * BlockSize,
        "failed-node download total mismatch");
  check(workers.size() >= 2, "global scheduling used fewer than two workers");
}

void configurable() {
  constexpr int FailedNode = 7;
  constexpr uint64_t BlockSize = 4096;
  std::vector<StripePlacement> stripes;
  for (int stripe_id : {7, 3, 1})
    stripes.push_back(placement(stripe_id, 64, 3, 5, BlockSize, 80));
  const auto plan =
      build_node_repair_plan("OLRC", stripes, FailedNode, nodes(80));
  check(plan.tasks.size() == stripes.size(),
        "configurable task count mismatch");
  for (size_t i = 0; i < stripes.size(); ++i) {
    const auto &task = plan.tasks[i];
    check(task.task_id == i && task.stripe_id == stripes[i].stripe_id,
          "non-contiguous stripe order changed");
    check(task.failed_block_id == (FailedNode - stripes[i].stripe_id + 80) % 80,
          "configurable failed block mismatch");
    verify_task_recovery(stripes[i], task, FailedNode);
  }
}

void invalid() {
  const auto healthy = nodes(106);
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {}, 105, healthy); }, "empty",
      "empty stripes accepted");

  const auto good = placement(12, 96, 3, 7, 16, 106);
  expect_throw<std::invalid_argument>(
      [&] {
        build_node_repair_plan("OLRC", {good, good}, 105, healthy);
      },
      "stripe 12", "duplicate stripe id accepted");

  auto wrong_size = good;
  wrong_size.stripe_id = 13;
  wrong_size.block_to_node.pop_back();
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {wrong_size}, 105, healthy); },
      "stripe 13", "placement size mismatch accepted");

  auto different_size = placement(13, 96, 3, 7, 17, 106);
  expect_throw<std::invalid_argument>(
      [&] {
        build_node_repair_plan("OLRC", {good, different_size}, 105, healthy);
      },
      "stripe 13", "different block sizes accepted");

  auto no_failed = good;
  no_failed.stripe_id = 14;
  std::replace(no_failed.block_to_node.begin(), no_failed.block_to_node.end(),
               105, 104);
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {no_failed}, 105, healthy); },
      "stripe 14", "stripe without failed-node block accepted");

  auto two_failed = good;
  two_failed.stripe_id = 15;
  two_failed.block_to_node[0] = 105;
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {two_failed}, 105, healthy); },
      "stripe 15", "stripe with two failed-node blocks accepted");

  auto negative_node = good;
  negative_node.stripe_id = 16;
  negative_node.block_to_node[0] = -1;
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {negative_node}, 105, healthy); },
      "stripe 16", "negative placement node accepted");

  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {good}, -1, healthy); },
      "non-negative", "negative failed node accepted");
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("AzureLRC", {good}, 105, healthy); },
      "unsupported", "unsupported code accepted");
}

} // namespace

int main() {
  try {
    baseline();
    configurable();
    invalid();
    std::cout << "repair_node_planner_test passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
