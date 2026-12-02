#ifndef REPAIR_WORKER_SCHEDULER_H
#define REPAIR_WORKER_SCHEDULER_H
#include <cstdint>
#include <map>
#include <vector>
namespace ECProject {
namespace RepairBoost {
struct RepairTask {
  uint64_t task_id;
  int stripe_id;
  int failed_block_id;
  std::vector<int> source_node_ids;
};
struct NodeLoad {
  uint64_t upload_bytes = 0;
  uint64_t download_bytes = 0;
  uint64_t assigned_tasks = 0;
};
struct RepairAssignment {
  uint64_t task_id;
  int stripe_id;
  int failed_block_id;
  int worker_node_id;
};
struct SchedulingResult {
  std::vector<RepairAssignment> assignments;
  std::map<int, NodeLoad> node_loads;
};
SchedulingResult assign_repair_workers(const std::vector<RepairTask> &tasks,
                                       int failed_node_id,
                                       const std::vector<int> &healthy_node_ids,
                                       uint64_t block_size);
} // namespace RepairBoost
} // namespace ECProject
#endif
