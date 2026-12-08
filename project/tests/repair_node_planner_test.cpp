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
        a.source_node_ids != b.source_node_ids ||
        a.coefficients != b.coefficients)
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

void verify_task_recovery(const std::string &code_type,
                          const StripePlacement &stripe,
                          const NodeRepairPlanTask &task, int failed_node) {
  SingleBlockRecoveryPlan expected;
  check(get_min_single_block_recovery_plan(stripe.k, stripe.r, stripe.z,
                                           code_type, task.failed_block_id,
                                           {task.failed_block_id}, expected),
        "single-block planning failed in test");
  check(task.source_block_ids == expected.source_block_ids,
        "source blocks differ from single-block planner");
  check(task.coefficients == expected.coefficients,
        "coefficients differ from single-block planner");
  check(task.selected_parity_block_id == expected.selected_parity_block_id,
        "selected parity differs from single-block planner");
  check(task.source_node_ids.size() == task.source_block_ids.size(),
        "source mapping size mismatch");
  check(task.coefficients.size() == task.source_block_ids.size(),
        "coefficient mapping size mismatch");
  for (size_t i = 0; i < task.source_block_ids.size(); ++i) {
    check(
        task.source_node_ids[i] ==
            stripe.block_to_node[static_cast<size_t>(task.source_block_ids[i])],
        "source node mapping mismatch");
    check(task.source_node_ids[i] != failed_node,
          "source mapped to failed node");
    check(task.coefficients[i] != 0, "zero recovery coefficient");
  }
}

void verify_direct_loads(const NodeRepairPlan &plan, int failed_node,
                         uint64_t block_size) {
  std::map<int, uint64_t> expected_uploads;
  uint64_t expected_source_count = 0;
  for (const auto &task : plan.tasks) {
    check(task.worker_node_id == failed_node,
          "task destination is not the failed node");
    for (int source_node_id : task.source_node_ids) {
      ++expected_source_count;
      ++expected_uploads[source_node_id];
    }
  }
  const auto &failed_load = plan.node_loads.at(failed_node);
  check(failed_load.upload_bytes == 0, "failed-node upload must be zero");
  check(failed_load.download_bytes == expected_source_count * block_size,
        "failed-node source download total mismatch");
  check(failed_load.assigned_tasks == plan.tasks.size(),
        "failed-node assigned task count mismatch");
  for (const auto &[node_id, load] : plan.node_loads) {
    if (node_id == failed_node)
      continue;
    const auto expected = expected_uploads.find(node_id);
    const uint64_t source_count =
        expected == expected_uploads.end() ? 0 : expected->second;
    check(load.upload_bytes == source_count * block_size,
          "source-node upload total mismatch");
    check(load.download_bytes == 0, "healthy-node download must be zero");
    check(load.assigned_tasks == 0,
          "healthy-node assigned task count must be zero");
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
  for (size_t i = 0; i < first.tasks.size(); ++i) {
    const auto &task = first.tasks[i];
    check(task.task_id == i, "task id does not follow input order");
    check(task.stripe_id == static_cast<int>(i), "stripe order changed");
    check(task.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "failed block formula mismatch");
    check(task.failed_node_id == FailedNode, "failed node mismatch");
    verify_task_recovery("OLRC", stripes[i], task, FailedNode);
  }
  verify_direct_loads(first, FailedNode, BlockSize);
}

void alrc_baseline() {
  constexpr int NodeCount = 106;
  constexpr int FailedNode = 105;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 7, BlockSize, NodeCount));

  const auto first =
      build_node_repair_plan("ALRC", stripes, FailedNode, nodes(NodeCount));
  const auto second =
      build_node_repair_plan("ALRC", stripes, FailedNode, nodes(NodeCount));
  check(first.tasks.size() == 30, "ALRC task count mismatch");
  check(same(first, second), "ALRC node repair plan is not deterministic");
  for (size_t i = 0; i < first.tasks.size(); ++i) {
    const auto &task = first.tasks[i];
    check(task.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "ALRC failed block formula mismatch");
    verify_task_recovery("ALRC", stripes[i], task, FailedNode);
  }
  verify_direct_loads(first, FailedNode, BlockSize);
}

void nlrc_baseline() {
  constexpr int NodeCount = 106;
  constexpr int FailedNode = 105;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 7, BlockSize, NodeCount));

  const auto first =
      build_node_repair_plan("NLRC", stripes, FailedNode, nodes(NodeCount));
  const auto second =
      build_node_repair_plan("NLRC", stripes, FailedNode, nodes(NodeCount));
  check(first.tasks.size() == 30, "NLRC task count mismatch");
  check(same(first, second), "NLRC node repair plan is not deterministic");
  for (size_t i = 0; i < first.tasks.size(); ++i) {
    const auto &task = first.tasks[i];
    check(task.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "NLRC failed block formula mismatch");
    verify_task_recovery("NLRC", stripes[i], task, FailedNode);
  }
  check(first.tasks.front().failed_block_id == 105,
        "NLRC first stripe does not fail tail local block");
  verify_direct_loads(first, FailedNode, BlockSize);
}

void azure_baseline() {
  constexpr int NodeCount = 103;
  constexpr int FailedNode = 102;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 4, BlockSize, NodeCount));

  const auto first =
      build_node_repair_plan("AzureLRC", stripes, FailedNode, nodes(NodeCount));
  const auto second =
      build_node_repair_plan("AzureLRC", stripes, FailedNode, nodes(NodeCount));
  check(first.tasks.size() == 30, "Azure task count mismatch");
  check(same(first, second), "Azure node repair plan is not deterministic");
  for (size_t i = 0; i < first.tasks.size(); ++i) {
    const auto &task = first.tasks[i];
    check(task.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "Azure failed block formula mismatch");
    verify_task_recovery("AzureLRC", stripes[i], task, FailedNode);
  }
  check(first.tasks[0].failed_block_id == 102 &&
            first.tasks[1].failed_block_id == 101 &&
            first.tasks[2].failed_block_id == 100 &&
            first.tasks[3].failed_block_id == 99 &&
            first.tasks[4].failed_block_id == 98 &&
            first.tasks[6].failed_block_id == 96 &&
            first.tasks[29].failed_block_id == 73,
        "Azure failed block coverage mismatch");
  verify_direct_loads(first, FailedNode, BlockSize);
}

void azure_other_parameters() {
  for (const auto parameters :
       {std::tuple{64, 3, 3, 70}, std::tuple{128, 3, 5, 136}}) {
    const auto [k, r, z, node_count] = parameters;
    std::vector<StripePlacement> stripes;
    for (int stripe_id = 0; stripe_id < 3; ++stripe_id)
      stripes.push_back(placement(stripe_id, k, r, z, 4096, node_count));
    const auto plan = build_node_repair_plan("AzureLRC", stripes,
                                             node_count - 1, nodes(node_count));
    check(plan.tasks.size() == stripes.size(),
          "Azure alternate parameter task count mismatch");
    verify_direct_loads(plan, node_count - 1, 4096);
  }
}

void optimal_baseline() {
  constexpr int NodeCount = 103;
  constexpr int FailedNode = 102;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 4, BlockSize, NodeCount));

  const auto first = build_node_repair_plan("OptimalLRC", stripes, FailedNode,
                                            nodes(NodeCount));
  const auto second = build_node_repair_plan("OptimalLRC", stripes, FailedNode,
                                             nodes(NodeCount));
  check(first.tasks.size() == 30, "OptimalLRC task count mismatch");
  check(same(first, second), "OptimalLRC node plan is not deterministic");
  for (size_t index = 0; index < first.tasks.size(); ++index) {
    const auto &task = first.tasks[index];
    check(task.failed_block_id == FailedNode - static_cast<int>(index),
          "OptimalLRC failed block sequence mismatch");
    verify_task_recovery("OptimalLRC", stripes[index], task, FailedNode);
  }
  check(first.tasks.front().failed_block_id == 102 &&
            first.tasks.back().failed_block_id == 73,
        "OptimalLRC failed block range mismatch");
  verify_direct_loads(first, FailedNode, BlockSize);
}

void optimal_other_parameters() {
  for (const auto &parameters :
       {std::tuple{64, 3, 3, 70}, std::tuple{128, 3, 5, 136}}) {
    const auto [k, r, z, node_count] = parameters;
    std::vector<StripePlacement> stripes;
    for (int stripe_id = 0; stripe_id < 3; ++stripe_id)
      stripes.push_back(placement(stripe_id, k, r, z, 4096, node_count));
    const auto plan = build_node_repair_plan("OptimalLRC", stripes,
                                             node_count - 1, nodes(node_count));
    check(plan.tasks.size() == stripes.size(),
          "OptimalLRC alternate parameter task count mismatch");
    verify_direct_loads(plan, node_count - 1, 4096);
    for (size_t index = 0; index < plan.tasks.size(); ++index)
      verify_task_recovery("OptimalLRC", stripes[index], plan.tasks[index],
                           node_count - 1);
  }
}

void uniform_baseline() {
  constexpr int NodeCount = 103;
  constexpr int FailedNode = 102;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 3, 4, BlockSize, NodeCount));

  const auto first = build_node_repair_plan("UniformLRC", stripes, FailedNode,
                                            nodes(NodeCount));
  const auto second = build_node_repair_plan("UniformLRC", stripes, FailedNode,
                                             nodes(NodeCount));
  check(first.tasks.size() == 30, "UniformLRC task count mismatch");
  check(same(first, second), "UniformLRC node plan is not deterministic");
  for (size_t index = 0; index < first.tasks.size(); ++index) {
    const auto &task = first.tasks[index];
    check(task.task_id == index && task.stripe_id == static_cast<int>(index),
          "UniformLRC task identity mismatch");
    check(task.failed_block_id == FailedNode - static_cast<int>(index),
          "UniformLRC failed block sequence mismatch");
    verify_task_recovery("UniformLRC", stripes[index], task, FailedNode);
  }
  check(first.tasks.front().failed_block_id == 102 &&
            first.tasks.back().failed_block_id == 73,
        "UniformLRC failed block range mismatch");
  verify_direct_loads(first, FailedNode, BlockSize);
}

void uniform_other_parameters() {
  for (const auto &parameters :
       {std::tuple{64, 3, 3, 70}, std::tuple{128, 3, 5, 136}}) {
    const auto [k, r, z, node_count] = parameters;
    std::vector<StripePlacement> stripes;
    for (int stripe_id = 0; stripe_id < 3; ++stripe_id)
      stripes.push_back(placement(stripe_id, k, r, z, 4096, node_count));
    const auto plan = build_node_repair_plan("UniformLRC", stripes,
                                             node_count - 1, nodes(node_count));
    check(plan.tasks.size() == stripes.size(),
          "UniformLRC alternate parameter task count mismatch");
    verify_direct_loads(plan, node_count - 1, 4096);
    for (size_t index = 0; index < plan.tasks.size(); ++index)
      verify_task_recovery("UniformLRC", stripes[index], plan.tasks[index],
                           node_count - 1);
  }
}

void hlrc_baseline() {
  constexpr int NodeCount = 106;
  constexpr int FailedNode = 105;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<StripePlacement> stripes;
  for (int stripe_id = 0; stripe_id < 30; ++stripe_id)
    stripes.push_back(placement(stripe_id, 96, 2, 8, BlockSize, NodeCount));

  const auto first =
      build_node_repair_plan("HLRC", stripes, FailedNode, nodes(NodeCount));
  const auto second =
      build_node_repair_plan("HLRC", stripes, FailedNode, nodes(NodeCount));
  check(first.tasks.size() == 30, "HLRC task count mismatch");
  check(same(first, second), "HLRC node plan is not deterministic");
  for (size_t index = 0; index < first.tasks.size(); ++index) {
    const auto &task = first.tasks[index];
    check(task.task_id == index && task.stripe_id == static_cast<int>(index),
          "HLRC task identity mismatch");
    check(task.failed_block_id == 105 - static_cast<int>(index),
          "HLRC failed block sequence mismatch");
    verify_task_recovery("HLRC", stripes[index], task, FailedNode);
  }
  check(first.tasks.front().failed_block_id == 105 &&
            first.tasks.back().failed_block_id == 76,
        "HLRC failed block range mismatch");
  verify_direct_loads(first, FailedNode, BlockSize);
}

void hlrc_other_parameters() {
  for (const auto &parameters :
       {std::tuple{64, 2, 6, 72}, std::tuple{128, 2, 10, 140}}) {
    const auto [k, r, z, node_count] = parameters;
    std::vector<StripePlacement> stripes;
    for (int stripe_id = 0; stripe_id < 3; ++stripe_id)
      stripes.push_back(placement(stripe_id, k, r, z, 4096, node_count));
    const auto plan = build_node_repair_plan("HLRC", stripes, node_count - 1,
                                             nodes(node_count));
    check(plan.tasks.size() == stripes.size(),
          "HLRC alternate parameter task count mismatch");
    verify_direct_loads(plan, node_count - 1, 4096);
    for (size_t index = 0; index < plan.tasks.size(); ++index)
      verify_task_recovery("HLRC", stripes[index], plan.tasks[index],
                           node_count - 1);
  }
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
  verify_direct_loads(plan, FailedNode, BlockSize);
  for (size_t i = 0; i < stripes.size(); ++i) {
    const auto &task = plan.tasks[i];
    check(task.task_id == i && task.stripe_id == stripes[i].stripe_id,
          "non-contiguous stripe order changed");
    check(task.failed_block_id == (FailedNode - stripes[i].stripe_id + 80) % 80,
          "configurable failed block mismatch");
    verify_task_recovery("OLRC", stripes[i], task, FailedNode);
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
      [&] { build_node_repair_plan("HLRC", {good}, 105, healthy); },
      "invalid repair code parameters", "invalid HLRC parameters accepted");
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("Unknown", {good}, 105, healthy); },
      "unsupported", "unsupported code accepted");
  expect_throw<std::invalid_argument>(
      [&] {
        build_node_repair_plan("OLRC", {good}, 105, {0, 0});
      },
      "unique", "duplicate healthy node accepted");
  expect_throw<std::invalid_argument>(
      [&] { build_node_repair_plan("OLRC", {good}, 105, {-1}); },
      "non-negative", "negative healthy node accepted");
  const auto empty_healthy_plan =
      build_node_repair_plan("OLRC", {good}, 105, {});
  check(empty_healthy_plan.tasks.front().worker_node_id == 105,
        "empty healthy list changed failed-node execution");
}

} // namespace

int main() {
  try {
    baseline();
    alrc_baseline();
    nlrc_baseline();
    azure_baseline();
    azure_other_parameters();
    optimal_baseline();
    optimal_other_parameters();
    uniform_baseline();
    uniform_other_parameters();
    hlrc_baseline();
    hlrc_other_parameters();
    configurable();
    invalid();
    std::cout << "repair_node_planner_test passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
