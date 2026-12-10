#ifndef RP_EXECUTOR_H
#define RP_EXECUTOR_H

#include "rp_planner.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ECProject {
namespace RepairBoost {

std::vector<uint8_t>
ExecuteRpSlice(const RpPlan &plan,
               const std::vector<std::vector<uint8_t>> &source_blocks,
               uint64_t slice_offset, size_t slice_length);
std::vector<uint8_t>
ExecuteRpPlan(const RpPlan &plan,
              const std::vector<std::vector<uint8_t>> &source_blocks);

} // namespace RepairBoost
} // namespace ECProject

#endif
