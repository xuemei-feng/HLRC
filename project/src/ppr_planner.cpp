#include "ppr_planner.h"

#include <set>
#include <stdexcept>
#include <utility>

namespace ECProject {
namespace RepairBoost {
namespace {

struct Participant {
  int node_id;
  std::optional<PprPartialId> partial_id;
};

} // namespace

PprPlan build_ppr_plan(const NodeRepairPlanTask &task, uint64_t block_size) {
  const size_t source_count = task.source_block_ids.size();
  if (block_size == 0)
    throw std::invalid_argument("block size must be positive");
  if (source_count == 0 || source_count > 96)
    throw std::invalid_argument("source count must be between 1 and 96");
  if (task.source_node_ids.size() != source_count ||
      task.coefficients.size() != source_count)
    throw std::invalid_argument("source blocks, nodes, and coefficients must align");
  if (task.failed_node_id < 0)
    throw std::invalid_argument("destination node must be non-negative");

  std::set<int> source_nodes;
  PprPlan plan{block_size, task.failed_node_id, {}, {}, 0,
               task.failed_node_id};
  plan.leaves.reserve(source_count);
  std::vector<Participant> participants;
  participants.reserve(source_count + 1);
  PprPartialId next_partial_id = 1;
  for (size_t i = 0; i < source_count; ++i) {
    if (task.source_block_ids[i] < 0)
      throw std::invalid_argument("source block must be non-negative");
    const int node_id = task.source_node_ids[i];
    if (node_id < 0)
      throw std::invalid_argument("source node must be non-negative");
    if (node_id == task.failed_node_id)
      throw std::invalid_argument("source node must differ from destination");
    if (!source_nodes.insert(node_id).second)
      throw std::invalid_argument("source nodes must be unique");
    if (task.coefficients[i] == 0)
      throw std::invalid_argument("coefficient must be non-zero");
    plan.leaves.push_back({task.source_block_ids[i], node_id,
                           task.coefficients[i], next_partial_id});
    participants.push_back({node_id, next_partial_id});
    ++next_partial_id;
  }
  participants.push_back({task.failed_node_id, std::nullopt});

  while (participants.size() > 1) {
    PprRound round;
    std::vector<Participant> next;
    next.reserve((participants.size() + 1) / 2);
    for (size_t i = 0; i + 1 < participants.size(); i += 2) {
      const Participant &sender = participants[i];
      const Participant &receiver = participants[i + 1];
      if (sender.node_id == task.failed_node_id || !sender.partial_id)
        throw std::logic_error("destination cannot send a partial");
      const PprPartialId output_id = next_partial_id++;
      round.transfers.push_back({sender.node_id, receiver.node_id,
                                 *sender.partial_id, receiver.partial_id,
                                 output_id});
      next.push_back({receiver.node_id, output_id});
    }
    if (participants.size() % 2 != 0)
      next.push_back(participants.back());
    plan.rounds.push_back(std::move(round));
    participants = std::move(next);
  }

  if (participants.front().node_id != task.failed_node_id ||
      !participants.front().partial_id)
    throw std::logic_error("PPR reduction did not finish at destination");
  plan.final_partial_id = *participants.front().partial_id;
  return plan;
}

} // namespace RepairBoost
} // namespace ECProject
