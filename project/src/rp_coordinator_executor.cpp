#include "rp_coordinator_executor.h"
#include <future>
#include <limits>
#include <sstream>
#include <vector>
#include <set>
namespace ECProject {
namespace RepairBoost {
PprExecutionResult execute_rp_single_block_task(
    const NodeRepairPlanTask &task, uint64_t session, uint64_t attempt,
    const std::map<int, PprNodeEndpoint> &nodes,
    const std::map<int, PprBlockMetadata> &blocks, uint32_t slice_size,
    const RpControlInvoker &invoke, std::chrono::milliseconds timeout,
    uint32_t window) {
  if (!session || !attempt || timeout.count() <= 0 || !window || window > 32 ||
      task.task_id == std::numeric_limits<uint64_t>::max())
    return {false, "invalid RP execution parameters"};
  auto failed = blocks.find(task.failed_block_id);
  if (failed == blocks.end())
    return {false, "missing failed block metadata"};
  RpPlan plan;
  try {
    plan = build_rp_plan(task, failed->second.size, slice_size);
  } catch (const std::exception &e) {
    return {false, e.what()};
  }
  uint64_t wire = task.task_id + 1;
  std::set<int> participants{plan.destination_node_id};
  for (auto &s : plan.stages)
    participants.insert(s.node_id);
  for (int n : participants)
    if (!nodes.count(n))
      return {false, "missing RP node"};
  auto base = [&](RpControlOperation op) {
    RpControlCommand c{op};
    c.session_id = session;
    c.task_id = wire;
    c.attempt_id = attempt;
    c.stripe_id = task.stripe_id;
    c.stage_count = plan.stages.size();
    c.logical_block_size = plan.block_size;
    c.slice_size = plan.slice_size;
    c.slice_count = plan.slice_count;
    c.failed_block_id = task.failed_block_id;
    c.failed_block_key = failed->second.key;
    c.timeout = timeout;
    c.window = window;
    return c;
  };
  auto cleanup = [&](RpControlOperation op) {
    std::string e;
    for (int n : participants) {
      auto c = base(op);
      auto r = invoke(n, c);
      if (!r.success) {
        if (!e.empty())
          e += "; ";
        e += r.error;
      }
    }
    return e;
  };
  auto fail = [&](std::string e) {
    auto a = cleanup(RpControlOperation::Abort);
    auto c = cleanup(RpControlOperation::Clear);
    if (!a.empty())
      e += "; abort: " + a;
    if (!c.empty())
      e += "; clear: " + c;
    return PprExecutionResult{false, e};
  };
  auto t = base(RpControlOperation::PrepareTarget);
  t.node_id = plan.destination_node_id;
  t.upstream_node_id = plan.stages.back().node_id;
  t.target_datanode_ip = nodes.at(plan.destination_node_id).datanode_ip;
  t.target_datanode_port = nodes.at(plan.destination_node_id).datanode_port;
  if (!invoke(plan.destination_node_id, t).success)
    return fail("target prepare failed");
  std::vector<std::pair<int, RpControlCommand>> stage_commands;
  stage_commands.reserve(plan.stages.size());
  for (auto it = plan.stages.rbegin(); it != plan.stages.rend(); ++it) {
    auto b = blocks.find(it->source_block_id);
    if (b == blocks.end())
      return fail("missing source metadata");
    auto c = base(RpControlOperation::PrepareStage);
    c.stage_index = it->stage_index;
    c.node_id = it->node_id;
    c.source_block_id = it->source_block_id;
    c.source_key = b->second.key;
    c.coefficient = it->coefficient;
    if (it->stage_index) {
      const auto &u = plan.stages[it->stage_index - 1];
      c.upstream_node_id = u.node_id;
      c.upstream_ip = nodes.at(u.node_id).ip;
      c.upstream_port = nodes.at(u.node_id).port;
    }
    if (it->stage_index + 1 < plan.stages.size()) {
      const auto &d = plan.stages[it->stage_index + 1];
      c.downstream_node_id = d.node_id;
      c.downstream_ip = nodes.at(d.node_id).ip;
      c.downstream_port = nodes.at(d.node_id).port;
    } else {
      c.downstream_node_id = plan.destination_node_id;
      c.downstream_ip = nodes.at(plan.destination_node_id).ip;
      c.downstream_port = nodes.at(plan.destination_node_id).port;
    }
    stage_commands.emplace_back(it->node_id, std::move(c));
  }

  std::vector<std::future<RpControlResult>> prepares;
  prepares.reserve(stage_commands.size());
  for (const auto &entry : stage_commands)
    prepares.push_back(std::async(std::launch::async, [&, entry] {
      return invoke(entry.first, entry.second);
    }));
  std::ostringstream prepare_errors;
  bool prepare_failed = false;
  for (size_t i = 0; i < prepares.size(); ++i) {
    const auto result = prepares[i].get();
    if (!result.success) {
      if (prepare_failed) prepare_errors << "; ";
      prepare_failed = true;
      prepare_errors << "node " << stage_commands[i].first << " stage "
                     << stage_commands[i].second.stage_index << ": "
                     << result.error;
    }
  }
  if (prepare_failed)
    return fail("stage prepare failed: " + prepare_errors.str());
  auto s = base(RpControlOperation::Start);
  s.stage_index = 0;
  s.node_id = plan.stages.front().node_id;
  auto r = invoke(s.node_id, s);
  if (!r.success)
    return fail("RP start failed: " + r.error);
  auto c = cleanup(RpControlOperation::Clear);
  return c.empty() ? PprExecutionResult{true, {}}
                   : PprExecutionResult{false, "clear failed: " + c};
}
} // namespace RepairBoost
} // namespace ECProject
