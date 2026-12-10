#ifndef RP_PLANNER_H
#define RP_PLANNER_H

#include "repair_node_planner.h"

#include <cstdint>
#include <vector>

namespace ECProject {
namespace RepairBoost {

struct RpStage {
  uint32_t stage_index;
  int node_id;
  int source_block_id;
  unsigned char coefficient;
};

struct RpPlan {
  uint64_t block_size;
  uint32_t slice_size;
  uint32_t slice_count;
  uint32_t last_slice_size;
  int destination_node_id;
  std::vector<RpStage> stages;
};

RpPlan build_rp_plan(const NodeRepairPlanTask &task, uint64_t block_size,
                     uint32_t slice_size);

} // namespace RepairBoost
} // namespace ECProject

#endif
