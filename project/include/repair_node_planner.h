#ifndef REPAIR_NODE_PLANNER_H
#define REPAIR_NODE_PLANNER_H

#include "repair_worker_scheduler.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace ECProject {
namespace RepairBoost {

struct StripePlacement {
  int stripe_id;
  int k;
  int r;
  int z;
  uint64_t block_size;
  std::vector<int> block_to_node;
};

struct NodeRepairPlanTask {
  uint64_t task_id;
  int stripe_id;
  int failed_block_id;
  int failed_node_id;
  // Execution and destination proxy; full-node repair sets this to
  // failed_node_id.
  int worker_node_id;
  int selected_parity_block_id;
  std::vector<int> source_block_ids;
  std::vector<int> source_node_ids;
  std::vector<unsigned char> coefficients;
};

struct NodeRepairPlan {
  std::vector<NodeRepairPlanTask> tasks;
  std::map<int, NodeLoad> node_loads;
};

// Input stripe order is preserved and defines deterministic task IDs.
NodeRepairPlan build_node_repair_plan(
    const std::string &code_type, const std::vector<StripePlacement> &stripes,
    int failed_node_id, const std::vector<int> &healthy_node_ids);

} // namespace RepairBoost
} // namespace ECProject

#endif
