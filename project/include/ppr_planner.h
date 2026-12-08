#ifndef PPR_PLANNER_H
#define PPR_PLANNER_H

#include "repair_node_planner.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace ECProject {
namespace RepairBoost {

using PprPartialId = uint64_t;

struct PprLeaf {
  int source_block_id;
  int source_node_id;
  unsigned char coefficient;
  PprPartialId partial_id;
};

struct PprTransfer {
  int sender_node_id;
  int receiver_node_id;
  PprPartialId sender_partial_id;
  std::optional<PprPartialId> receiver_partial_id;
  PprPartialId output_partial_id;
};

struct PprRound {
  std::vector<PprTransfer> transfers;
};

struct PprPlan {
  uint64_t block_size;
  int destination_node_id;
  std::vector<PprLeaf> leaves;
  std::vector<PprRound> rounds;
  PprPartialId final_partial_id;
  int final_owner_node_id;
};

PprPlan build_ppr_plan(const NodeRepairPlanTask &task, uint64_t block_size);

} // namespace RepairBoost
} // namespace ECProject

#endif
