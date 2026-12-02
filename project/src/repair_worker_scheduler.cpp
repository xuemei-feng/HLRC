#include "repair_worker_scheduler.h"
#include <algorithm>
#include <limits>
#include <set>
#include <stdexcept>
#include <tuple>
namespace ECProject {
namespace RepairBoost {
namespace {
void add(uint64_t &value, uint64_t amount) {
  if (amount > std::numeric_limits<uint64_t>::max() - value)
    throw std::overflow_error("scheduler byte overflow");
  value += amount;
}
void apply(std::map<int, NodeLoad> &loads, const RepairTask &task, int worker,
           int failed, uint64_t bytes) {
  for (int source : task.source_node_ids)
    if (source != worker) {
      add(loads[source].upload_bytes, bytes);
      add(loads[worker].download_bytes, bytes);
    }
  add(loads[worker].upload_bytes, bytes);
  add(loads[failed].download_bytes, bytes);
  if (loads[worker].assigned_tasks == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("scheduler task overflow");
  ++loads[worker].assigned_tasks;
}
uint64_t maximum(const std::map<int, NodeLoad> &loads, int failed) {
  uint64_t result = 0;
  for (const auto &[node, load] : loads)
    if (node != failed)
      result =
          std::max(result, std::max(load.upload_bytes, load.download_bytes));
  return result;
}
} // namespace
SchedulingResult assign_repair_workers(const std::vector<RepairTask> &tasks,
                                       int failed,
                                       const std::vector<int> &healthy,
                                       uint64_t bytes) {
  if (!bytes)
    throw std::invalid_argument("block_size must be positive");
  if (failed < 0)
    throw std::invalid_argument("failed node must be non-negative");
  std::set<int> seen_nodes;
  std::vector<int> candidates;
  for (int node : healthy) {
    if (node < 0)
      throw std::invalid_argument("healthy node must be non-negative");
    if (!seen_nodes.insert(node).second)
      throw std::invalid_argument("healthy nodes must be unique");
    if (node != failed)
      candidates.push_back(node);
  }
  if (candidates.empty())
    throw std::invalid_argument("no worker candidate");
  std::sort(candidates.begin(), candidates.end());
  std::set<uint64_t> seen_tasks;
  for (const auto &task : tasks) {
    if (!seen_tasks.insert(task.task_id).second)
      throw std::invalid_argument("task ids must be unique");
    for (int source : task.source_node_ids)
      if (source < 0 || source == failed)
        throw std::invalid_argument("invalid source node");
  }
  SchedulingResult result;
  for (int node : healthy)
    result.node_loads.emplace(node, NodeLoad{});
  result.node_loads.emplace(failed, NodeLoad{});
  for (const auto &task : tasks)
    for (int source : task.source_node_ids)
      result.node_loads.emplace(source, NodeLoad{});
  for (const auto &task : tasks) {
    int selected = -1;
    std::map<int, NodeLoad> selected_loads;
    std::tuple<uint64_t, int, uint64_t, uint64_t, int> selected_score;
    for (int worker : candidates) {
      auto simulated = result.node_loads;
      apply(simulated, task, worker, failed, bytes);
      int local = static_cast<int>(std::count(
          task.source_node_ids.begin(), task.source_node_ids.end(), worker));
      const auto &load = simulated.at(worker);
      auto score =
          std::make_tuple(maximum(simulated, failed), -local,
                          load.assigned_tasks, load.download_bytes, worker);
      if (selected < 0 || score < selected_score) {
        selected = worker;
        selected_loads = std::move(simulated);
        selected_score = score;
      }
    }
    result.node_loads = std::move(selected_loads);
    result.assignments.push_back(
        {task.task_id, task.stripe_id, task.failed_block_id, selected});
  }
  return result;
}
} // namespace RepairBoost
} // namespace ECProject
