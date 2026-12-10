#ifndef PPR_COORDINATOR_EXECUTOR_H
#define PPR_COORDINATOR_EXECUTOR_H

#include "ppr_double_block_plan.h"
#include "ppr_planner.h"
#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ECProject {
namespace RepairBoost {

enum class PprControlOperation {
  PrepareLeaf,
  Forward,
  Reduce,
  Finalize,
  Abort,
  Clear
};

struct PprControlCommand {
  PprControlOperation operation;
  uint64_t session_id = 0;
  uint64_t task_id = 0;
  uint64_t input_partial_id = 0;
  std::optional<uint64_t> local_partial_id;
  uint64_t output_partial_id = 0;
  uint64_t stripe_id = 0;
  uint64_t round = 0;
  uint64_t block_size = 0;
  int source_node_id = -1;
  int source_block_id = -1;
  std::string source_key;
  uint8_t coefficient = 0;
  int sender_node_id = -1;
  int receiver_node_id = -1;
  std::string receiver_ip;
  int receiver_port = -1;
  std::chrono::milliseconds timeout{0};
  int failed_block_id = -1;
  std::string failed_block_key;
  int destination_node_id = -1;
  std::string owner_ip;
  int owner_port = -1;
};
struct PprControlResult {
  bool success = false;
  std::string error;
};
struct PprNodeEndpoint {
  std::string ip;
  int port = -1;
  std::string datanode_ip;
  int datanode_port = -1;
};

enum class DoubleBlockPprControlOperation { PrepareLeaf, Forward, Reduce, Finalize, Abort, Clear };
struct DoubleBlockPprFinalizeTarget {
  int failed_block_id = -1;
  std::string failed_block_key;
  int owner_node_id = -1;
  std::string owner_ip;
  int owner_port = -1;
};
struct DoubleBlockPprControlCommand {
  DoubleBlockPprControlOperation operation;
  uint64_t session_id = 0, task_id = 0, input_partial_id = 0;
  std::optional<uint64_t> local_partial_id;
  uint64_t output_partial_id = 0, stripe_id = 0, round = 0;
  uint64_t logical_block_size = 0;
  int source_node_id = -1, source_block_id = -1;
  std::string source_key;
  std::array<uint8_t, 2> coefficients{{0, 0}};
  int sender_node_id = -1, receiver_node_id = -1;
  std::string receiver_ip;
  int receiver_port = -1;
  std::chrono::milliseconds timeout{0};
  int destination_node_id = -1;
  std::array<DoubleBlockPprFinalizeTarget, 2> targets;
};
struct PprBlockMetadata {
  std::string key;
  uint64_t size = 0;
};
using PprControlInvoker =
    std::function<PprControlResult(int, const PprControlCommand &)>;
using DoubleBlockPprControlInvoker =
    std::function<PprControlResult(int, const DoubleBlockPprControlCommand &)>;
struct PprStageTiming {
  double prepare_seconds = 0.0;
  std::vector<double> round_seconds;
  double finalize_seconds = 0.0;
  double cleanup_seconds = 0.0;
};
struct PprExecutionResult {
  bool success = false;
  std::string error;
  PprStageTiming timing;
};

PprExecutionResult execute_ppr_single_block_task(
    const NodeRepairPlanTask &task, uint64_t session_id,
    const std::map<int, PprNodeEndpoint> &nodes,
    const std::map<int, PprBlockMetadata> &blocks,
    const PprControlInvoker &invoke,
    std::chrono::milliseconds operation_timeout = std::chrono::seconds(30));
PprExecutionResult execute_ppr_double_block_plan(
    const DoubleBlockPprPlan &plan, uint64_t session_id, uint64_t base_task_id,
    const std::map<int, PprNodeEndpoint> &nodes,
    const std::map<int, PprBlockMetadata> &blocks,
    const PprControlInvoker &single_invoke,
    const DoubleBlockPprControlInvoker &double_invoke,
    std::chrono::milliseconds operation_timeout = std::chrono::seconds(30));

} // namespace RepairBoost
} // namespace ECProject
#endif
