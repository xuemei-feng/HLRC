#include "ppr_coordinator_executor.h"
#include <future>
#include <limits>
#include <set>
#include <sstream>
namespace ECProject {
namespace RepairBoost {
namespace {
std::string JoinDouble(const std::vector<std::string> &e) {
  std::ostringstream o;
  for (size_t i = 0; i < e.size(); ++i) {
    if (i)
      o << "; ";
    o << e[i];
  }
  return o.str();
}
PprExecutionResult FailDouble(const std::string &s) {
  return {false, "double-block PPR: " + s};
}
NodeRepairPlanTask ToTask(const DoubleBlockPprSingleOutputEquation &e,
                          uint64_t id) {
  return {id,
          (int)e.stripe_id,
          e.failed_block_id,
          e.failed_target_node_id,
          e.failed_target_node_id,
          e.failed_block_id,
          e.source_block_ids,
          e.source_node_ids,
          e.coefficients};
}
} // namespace
PprExecutionResult execute_ppr_double_block_plan(
    const DoubleBlockPprPlan &p, uint64_t session, uint64_t base,
    const std::map<int, PprNodeEndpoint> &nodes,
    const std::map<int, PprBlockMetadata> &blocks,
    const PprControlInvoker &single, const DoubleBlockPprControlInvoker &invoke,
    std::chrono::milliseconds timeout) {
  if (!session || timeout.count() <= 0 ||
      base > std::numeric_limits<uint64_t>::max() - 3)
    return FailDouble("invalid session, task range, or timeout");
  auto run = [&](const auto &e, uint64_t id) {
    return execute_ppr_single_block_task(ToTask(e, id), session, nodes, blocks,
                                         single, timeout);
  };
  if (p.mode() == DoubleBlockPprExecutionMode::Independent) {
    const auto &e =
        std::get<DoubleBlockPprIndependentEquations>(p.payload()).equations;
    auto a = std::async(std::launch::async, [&] { return run(e[0], base); });
    auto b =
        std::async(std::launch::async, [&] { return run(e[1], base + 1); });
    auto x = a.get(), y = b.get();
    std::vector<std::string> z;
    if (!x.success)
      z.push_back("output 0: " + x.error);
    if (!y.success)
      z.push_back("output 1: " + y.error);
    return z.empty() ? PprExecutionResult{true, {}} : FailDouble(JoinDouble(z));
  }
  if (p.mode() == DoubleBlockPprExecutionMode::Sequential) {
    const auto &s =
        std::get<DoubleBlockPprSequentialEquations>(p.payload()).stages;
    for (size_t i = 0; i < 2; ++i) {
      auto r = run(s[i], base + i);
      if (!r.success)
        return FailDouble("stage " + std::to_string(i) + ": " + r.error);
    }
    return {true, {}};
  }
  const auto &e = std::get<DoubleBlockPprSharedEquation>(p.payload());
  NodeRepairPlanTask t{
      base,
      (int)e.stripe_id,
      e.failed_block_ids[0],
      e.failed_target_node_ids[0],
      e.failed_target_node_ids[0],
      e.failed_block_ids[0],
      e.source_block_ids,
      e.source_node_ids,
      std::vector<unsigned char>(e.source_block_ids.size(), 1)};
  PprPlan topology;
  try {
    topology = build_ppr_plan(t, e.block_size);
  } catch (const std::exception &x) {
    return FailDouble(x.what());
  }
  uint64_t wire = base + 1;
  size_t n = e.source_block_ids.size();
  std::map<int, std::array<uint8_t, 2>> coef;
  for (size_t i = 0; i < n; ++i)
    coef[e.source_block_ids[i]] = {{e.coefficients[i], e.coefficients[n + i]}};
  std::set<int> participants{e.failed_target_node_ids[0]};
  participants.insert(e.source_node_ids.begin(), e.source_node_ids.end());
  for (int x : participants)
    if (!nodes.count(x))
      return FailDouble("missing node " + std::to_string(x));
  for (int x : e.failed_block_ids)
    if (!blocks.count(x))
      return FailDouble("missing failed block metadata " + std::to_string(x));
  auto cleanup = [&](DoubleBlockPprControlOperation op) {
    std::vector<std::future<std::pair<int, PprControlResult>>> fs;
    for (int x : participants)
      fs.push_back(std::async(std::launch::async, [&, x] {
        DoubleBlockPprControlCommand c{op};
        c.session_id = session;
        c.task_id = wire;
        return std::make_pair(x, invoke(x, c));
      }));
    std::vector<std::string> er;
    for (auto &f : fs) {
      auto r = f.get();
      if (!r.second.success)
        er.push_back("node " + std::to_string(r.first) + ": " + r.second.error);
    }
    return er;
  };
  auto abort = [&](const std::string &s) {
    auto er = cleanup(DoubleBlockPprControlOperation::Abort);
    return FailDouble(
        s + (er.empty() ? "" : "; abort cleanup failed: " + JoinDouble(er)));
  };
  std::vector<std::future<std::pair<int, PprControlResult>>> prep;
  std::vector<std::string> er;
  for (auto leaf : topology.leaves) {
    auto m = blocks.find(leaf.source_block_id);
    if (m == blocks.end()) {
      er.push_back("missing source block " +
                   std::to_string(leaf.source_block_id));
      continue;
    }
    prep.push_back(std::async(std::launch::async, [&, leaf, m] {
      DoubleBlockPprControlCommand c{
          DoubleBlockPprControlOperation::PrepareLeaf};
      c.session_id = session;
      c.task_id = wire;
      c.output_partial_id = leaf.partial_id;
      c.stripe_id = e.stripe_id;
      c.logical_block_size = e.block_size;
      c.source_node_id = leaf.source_node_id;
      c.source_block_id = leaf.source_block_id;
      c.source_key = m->second.key;
      c.coefficients = coef.at(leaf.source_block_id);
      return std::make_pair(leaf.source_node_id,
                            invoke(leaf.source_node_id, c));
    }));
  }
  for (auto &f : prep) {
    auto r = f.get();
    if (!r.second.success)
      er.push_back("prepare node " + std::to_string(r.first) + ": " +
                   r.second.error);
  }
  if (!er.empty())
    return abort(JoinDouble(er));
  for (size_t round = 0; round < topology.rounds.size(); ++round) {
    std::vector<std::future<PprExecutionResult>> fs;
    for (auto tr : topology.rounds[round].transfers)
      fs.push_back(std::async(std::launch::async, [&, tr, round] {
        std::promise<void> signal;
        auto ready = signal.get_future();
        auto red = std::async(std::launch::async,
                              [&, tr, round, s = std::move(signal)]() mutable {
                                DoubleBlockPprControlCommand c{
                                    DoubleBlockPprControlOperation::Reduce};
                                c.session_id = session;
                                c.task_id = wire;
                                c.input_partial_id = tr.sender_partial_id;
                                c.local_partial_id = tr.receiver_partial_id;
                                c.output_partial_id = tr.output_partial_id;
                                c.stripe_id = e.stripe_id;
                                c.round = round;
                                c.logical_block_size = e.block_size;
                                c.sender_node_id = tr.sender_node_id;
                                c.receiver_node_id = tr.receiver_node_id;
                                c.timeout = timeout;
                                s.set_value();
                                return invoke(tr.receiver_node_id, c);
                              });
        ready.wait();
        auto ep = nodes.at(tr.receiver_node_id);
        DoubleBlockPprControlCommand c{DoubleBlockPprControlOperation::Forward};
        c.session_id = session;
        c.task_id = wire;
        c.input_partial_id = tr.sender_partial_id;
        c.stripe_id = e.stripe_id;
        c.round = round;
        c.logical_block_size = e.block_size;
        c.sender_node_id = tr.sender_node_id;
        c.receiver_node_id = tr.receiver_node_id;
        c.receiver_ip = ep.ip;
        c.receiver_port = ep.port;
        auto sent = invoke(tr.sender_node_id, c), reduced = red.get();
        if (!sent.success)
          return PprExecutionResult{false, "round " + std::to_string(round) +
                                               " sender: " + sent.error};
        if (!reduced.success)
          return PprExecutionResult{false, "round " + std::to_string(round) +
                                               " receiver: " + reduced.error};
        return PprExecutionResult{true, {}};
      }));
    er.clear();
    for (auto &f : fs) {
      auto r = f.get();
      if (!r.success)
        er.push_back(r.error);
    }
    if (!er.empty())
      return abort(JoinDouble(er));
  }
  DoubleBlockPprControlCommand final{DoubleBlockPprControlOperation::Finalize};
  final.session_id = session;
  final.task_id = wire;
  final.input_partial_id = topology.final_partial_id;
  final.logical_block_size = e.block_size;
  final.destination_node_id = e.failed_target_node_ids[0];
  for (size_t i = 0; i < 2; ++i) {
    auto ep = nodes.at(e.failed_target_node_ids[i]);
    final.targets[i] = {e.failed_block_ids[i],
                        blocks.at(e.failed_block_ids[i]).key,
                        e.failed_target_node_ids[i],
                        ep.datanode_ip.empty() ? ep.ip : ep.datanode_ip,
                        ep.datanode_port < 0 ? ep.port : ep.datanode_port};
  }
  auto r = invoke(e.failed_target_node_ids[0], final);
  if (!r.success)
    return abort("finalize: " + r.error);
  er = cleanup(DoubleBlockPprControlOperation::Clear);
  return er.empty() ? PprExecutionResult{true, {}}
                    : FailDouble("clear cleanup failed: " + JoinDouble(er));
}
} // namespace RepairBoost
} // namespace ECProject
