#include "ppr_coordinator_executor.h"

#include <future>
#include <limits>
#include <set>
#include <sstream>
#include <vector>

namespace ECProject {
namespace RepairBoost {
namespace {
std::string Context(const NodeRepairPlanTask &task, const std::string &detail) {
  return "stripe " + std::to_string(task.stripe_id) + " block " +
         std::to_string(task.failed_block_id) + ": " + detail;
}
std::string Join(const std::vector<std::string> &errors) {
  std::ostringstream out;
  for (size_t i = 0; i < errors.size(); ++i) {
    if (i)
      out << "; ";
    out << errors[i];
  }
  return out.str();
}
} // namespace

PprExecutionResult execute_ppr_single_block_task(
    const NodeRepairPlanTask &task, uint64_t session_id,
    const std::map<int, PprNodeEndpoint> &nodes,
    const std::map<int, PprBlockMetadata> &blocks,
    const PprControlInvoker &invoke, std::chrono::milliseconds timeout) {
  if (!session_id || task.task_id == std::numeric_limits<uint64_t>::max() ||
      timeout.count() <= 0)
    return {false, Context(task, "invalid session, task, or timeout")};
  auto failed = blocks.find(task.failed_block_id);
  if (failed == blocks.end())
    return {false, Context(task, "missing failed block metadata")};

  // Planner IDs are zero-based; the executor reserves zero as invalid.
  const uint64_t wire_task_id = task.task_id + 1;
  PprPlan plan;
  try {
    plan = build_ppr_plan(task, failed->second.size);
  } catch (const std::exception &error) {
    return {false, Context(task, error.what())};
  }
  std::set<int> participants{plan.destination_node_id};
  for (const auto &leaf : plan.leaves)
    participants.insert(leaf.source_node_id);
  for (int node : participants)
    if (!nodes.count(node))
      return {false, Context(task, "missing node " + std::to_string(node))};

  PprStageTiming timing;
  auto cleanup = [&](PprControlOperation operation) {
    const auto cleanup_start = std::chrono::steady_clock::now();
    std::vector<std::future<std::pair<int, PprControlResult>>> futures;
    for (int node : participants) {
      futures.push_back(std::async(std::launch::async, [&, node] {
        PprControlCommand command{operation};
        command.session_id = session_id;
        command.task_id = wire_task_id;
        return std::make_pair(node, invoke(node, command));
      }));
    }
    std::vector<std::string> errors;
    for (auto &future : futures) {
      auto result = future.get();
      if (!result.second.success)
        errors.push_back("node " + std::to_string(result.first) + ": " +
                         result.second.error);
    }
    timing.cleanup_seconds += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - cleanup_start).count();
    return errors;
  };
  auto abort = [&](const std::string &primary) {
    std::string error = Context(task, primary);
    const auto errors = cleanup(PprControlOperation::Abort);
    if (!errors.empty())
      error += "; abort cleanup failed: " + Join(errors);
    return PprExecutionResult{false, error, timing};
  };

  const auto prepare_start = std::chrono::steady_clock::now();
  std::vector<std::future<std::pair<int, PprControlResult>>> prepares;
  std::vector<std::string> prepare_errors;
  for (const auto &leaf : plan.leaves) {
    auto block = blocks.find(leaf.source_block_id);
    if (block == blocks.end()) {
      prepare_errors.push_back("missing source block " +
                               std::to_string(leaf.source_block_id));
      continue;
    }
    prepares.push_back(std::async(std::launch::async, [&, leaf, block] {
      PprControlCommand command{PprControlOperation::PrepareLeaf};
      command.session_id = session_id;
      command.task_id = wire_task_id;
      command.output_partial_id = leaf.partial_id;
      command.stripe_id = task.stripe_id;
      command.block_size = plan.block_size;
      command.source_node_id = leaf.source_node_id;
      command.source_block_id = leaf.source_block_id;
      command.source_key = block->second.key;
      command.coefficient = leaf.coefficient;
      return std::make_pair(leaf.source_node_id,
                            invoke(leaf.source_node_id, command));
    }));
  }
  for (auto &future : prepares) {
    auto result = future.get();
    if (!result.second.success)
      prepare_errors.push_back("prepare node " + std::to_string(result.first) +
                               ": " + result.second.error);
  }
  timing.prepare_seconds = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - prepare_start).count();
  if (!prepare_errors.empty())
    return abort(Join(prepare_errors));

  for (size_t round = 0; round < plan.rounds.size(); ++round) {
    const auto round_start = std::chrono::steady_clock::now();
    std::vector<std::future<PprExecutionResult>> transfers;
    for (const auto &transfer : plan.rounds[round].transfers) {
      transfers.push_back(std::async(std::launch::async, [&, transfer, round] {
        std::promise<void> reduce_entered_promise;
        auto reduce_entered = reduce_entered_promise.get_future();
        auto reduce =
            std::async(std::launch::async,
                       [&, transfer, round,
                        entered = std::move(reduce_entered_promise)]() mutable {
                         PprControlCommand command{PprControlOperation::Reduce};
                         command.session_id = session_id;
                         command.task_id = wire_task_id;
                         command.input_partial_id = transfer.sender_partial_id;
                         command.local_partial_id =
                             transfer.receiver_partial_id;
                         command.output_partial_id = transfer.output_partial_id;
                         command.stripe_id = task.stripe_id;
                         command.round = round;
                         command.block_size = plan.block_size;
                         command.sender_node_id = transfer.sender_node_id;
                         command.receiver_node_id = transfer.receiver_node_id;
                         command.timeout = timeout;
                         entered.set_value();
                         return invoke(transfer.receiver_node_id, command);
                       });
        reduce_entered.wait();
        const auto &endpoint = nodes.at(transfer.receiver_node_id);
        PprControlCommand forward{PprControlOperation::Forward};
        forward.session_id = session_id;
        forward.task_id = wire_task_id;
        forward.input_partial_id = transfer.sender_partial_id;
        forward.stripe_id = task.stripe_id;
        forward.round = round;
        forward.block_size = plan.block_size;
        forward.sender_node_id = transfer.sender_node_id;
        forward.receiver_node_id = transfer.receiver_node_id;
        forward.receiver_ip = endpoint.ip;
        forward.receiver_port = endpoint.port;
        const auto sent = invoke(transfer.sender_node_id, forward);
        const auto reduced = reduce.get();
        if (!sent.success)
          return PprExecutionResult{
              false, "round " + std::to_string(round) + " sender " +
                         std::to_string(transfer.sender_node_id) + ": " +
                         sent.error};
        if (!reduced.success)
          return PprExecutionResult{
              false, "round " + std::to_string(round) + " receiver " +
                         std::to_string(transfer.receiver_node_id) + ": " +
                         reduced.error};
        return PprExecutionResult{true, {}};
      }));
    }
    std::vector<std::string> round_errors;
    for (auto &future : transfers) {
      auto result = future.get();
      if (!result.success)
        round_errors.push_back(result.error);
    }
    timing.round_seconds.push_back(std::chrono::duration<double>(
        std::chrono::steady_clock::now() - round_start).count());
    if (!round_errors.empty())
      return abort(Join(round_errors));
  }

  const auto finalize_start = std::chrono::steady_clock::now();
  const auto &owner = nodes.at(plan.destination_node_id);
  const std::string &owner_ip = owner.datanode_ip.empty() ? owner.ip : owner.datanode_ip;
  const int owner_port = owner.datanode_port < 0 ? owner.port : owner.datanode_port;
  PprControlCommand finalize{PprControlOperation::Finalize};
  finalize.session_id = session_id;
  finalize.task_id = wire_task_id;
  finalize.input_partial_id = plan.final_partial_id;
  finalize.block_size = plan.block_size;
  finalize.failed_block_id = task.failed_block_id;
  finalize.failed_block_key = failed->second.key;
  finalize.destination_node_id = plan.destination_node_id;
  finalize.owner_ip = owner_ip;
  finalize.owner_port = owner_port;
  auto result = invoke(plan.destination_node_id, finalize);
  timing.finalize_seconds = std::chrono::duration<double>(
      std::chrono::steady_clock::now() - finalize_start).count();
  if (!result.success)
    return abort("finalize: " + result.error);

  const auto clear_errors = cleanup(PprControlOperation::Clear);
  if (!clear_errors.empty())
    return {false,
            Context(task, "clear cleanup failed: " + Join(clear_errors)),
            timing};
  return {true, {}, timing};
}

} // namespace RepairBoost
} // namespace ECProject
