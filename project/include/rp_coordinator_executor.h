#ifndef RP_COORDINATOR_EXECUTOR_H
#define RP_COORDINATOR_EXECUTOR_H
#include "ppr_coordinator_executor.h"
#include "rp_planner.h"
#include <chrono>
#include <functional>
#include <map>
namespace ECProject {
namespace RepairBoost {
enum class RpControlOperation {
  PrepareStage,
  PrepareTarget,
  Start,
  Abort,
  Clear
};
struct RpControlCommand {
  RpControlOperation operation;
  uint64_t session_id = 0, task_id = 0, attempt_id = 0, stripe_id = 0;
  uint32_t stage_index = 0, stage_count = 0;
  int node_id = -1, source_block_id = -1;
  std::string source_key;
  uint8_t coefficient = 0;
  uint64_t logical_block_size = 0;
  uint32_t slice_size = 0, slice_count = 0;
  int upstream_node_id = -1, downstream_node_id = -1;
  std::string upstream_ip, downstream_ip;
  int upstream_port = -1, downstream_port = -1, failed_block_id = -1;
  std::string failed_block_key, target_datanode_ip;
  int target_datanode_port = -1;
  std::chrono::milliseconds timeout{0};
  uint32_t window = 32;
};
struct RpControlResult {
  bool success = false;
  std::string error;
};
using RpControlInvoker =
    std::function<RpControlResult(int, const RpControlCommand &)>;
PprExecutionResult execute_rp_single_block_task(
    const NodeRepairPlanTask &, uint64_t, uint64_t,
    const std::map<int, PprNodeEndpoint> &,
    const std::map<int, PprBlockMetadata> &, uint32_t, const RpControlInvoker &,
    std::chrono::milliseconds = std::chrono::seconds(30), uint32_t = 32);
} // namespace RepairBoost
} // namespace ECProject
#endif
