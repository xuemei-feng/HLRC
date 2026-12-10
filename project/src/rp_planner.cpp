#include "rp_planner.h"

#include "rp_transport.h"

#include <limits>
#include <set>
#include <stdexcept>

namespace ECProject {
namespace RepairBoost {

RpPlan build_rp_plan(const NodeRepairPlanTask &task, uint64_t block_size,
                     uint32_t slice_size) {
  if (block_size == 0)
    throw std::invalid_argument("RP block size must be non-zero");
  if (slice_size == 0)
    throw std::invalid_argument("RP slice size must be non-zero");
  if (slice_size > kRpMaxSliceSize)
    throw std::invalid_argument("RP slice size exceeds transport maximum");
  const size_t source_count = task.source_block_ids.size();
  if (source_count == 0)
    throw std::invalid_argument("RP sources must not be empty");
  if (task.source_node_ids.size() != source_count ||
      task.coefficients.size() != source_count)
    throw std::invalid_argument(
        "RP source blocks, nodes, and coefficients must have equal lengths");
  if (task.failed_node_id < 0)
    throw std::invalid_argument("RP destination node must be non-negative");
  if (task.worker_node_id < 0)
    throw std::invalid_argument("RP worker node must be non-negative");
  if (task.worker_node_id != task.failed_node_id)
    throw std::invalid_argument("RP worker node must equal failed node");

  const uint64_t slice_count64 =
      block_size / slice_size + (block_size % slice_size != 0 ? 1U : 0U);
  if (slice_count64 > std::numeric_limits<uint32_t>::max())
    throw std::invalid_argument("RP slice count exceeds uint32 range");
  const uint32_t slice_count = static_cast<uint32_t>(slice_count64);
  const uint32_t last_slice_size = static_cast<uint32_t>(
      block_size - static_cast<uint64_t>(slice_count - 1) * slice_size);

  RpPlan plan{block_size,      slice_size,          slice_count,
              last_slice_size, task.failed_node_id, {}};
  plan.stages.reserve(source_count);
  std::set<int> blocks;
  std::set<int> nodes;
  for (size_t i = 0; i < source_count; ++i) {
    const int block = task.source_block_ids[i];
    const int node = task.source_node_ids[i];
    if (block < 0)
      throw std::invalid_argument("RP source block must be non-negative");
    if (node < 0)
      throw std::invalid_argument("RP source node must be non-negative");
    if (node == task.failed_node_id)
      throw std::invalid_argument(
          "RP source node must differ from destination");
    if (!blocks.insert(block).second)
      throw std::invalid_argument("RP source block IDs must be unique");
    if (!nodes.insert(node).second)
      throw std::invalid_argument("RP source node IDs must be unique");
    if (task.coefficients[i] == 0)
      throw std::invalid_argument("RP coefficient must be non-zero");
    if (i > std::numeric_limits<uint32_t>::max())
      throw std::invalid_argument("RP stage count exceeds uint32 range");
    plan.stages.push_back(
        {static_cast<uint32_t>(i), node, block, task.coefficients[i]});
  }
  return plan;
}

} // namespace RepairBoost
} // namespace ECProject
