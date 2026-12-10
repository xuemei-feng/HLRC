#include "rp_executor.h"

#include "repair_partial_ops.h"

#include <limits>
#include <stdexcept>

namespace ECProject {
namespace RepairBoost {
namespace {

void ValidateInputs(const RpPlan &plan,
                    const std::vector<std::vector<uint8_t>> &source_blocks) {
  if (source_blocks.size() != plan.stages.size())
    throw std::invalid_argument("RP source block count does not match stages");
  if (plan.block_size > std::numeric_limits<size_t>::max())
    throw std::invalid_argument("RP block size exceeds addressable memory");
  for (const auto &block : source_blocks)
    if (block.size() != static_cast<size_t>(plan.block_size))
      throw std::invalid_argument("RP source block size does not match plan");
}

} // namespace

std::vector<uint8_t>
ExecuteRpSlice(const RpPlan &plan,
               const std::vector<std::vector<uint8_t>> &source_blocks,
               uint64_t slice_offset, size_t slice_length) {
  ValidateInputs(plan, source_blocks);
  if (slice_length == 0 || slice_length > plan.slice_size ||
      slice_offset > plan.block_size ||
      slice_length > plan.block_size - slice_offset)
    throw std::invalid_argument("RP slice range is invalid");
  std::vector<uint8_t> partial(slice_length, 0);
  for (size_t stage = 0; stage < plan.stages.size(); ++stage) {
    if (plan.stages[stage].stage_index != stage)
      throw std::invalid_argument("RP stage indices must be contiguous");
    RepairGfMultiplyXorAccumulate(
        source_blocks[stage].data() + static_cast<size_t>(slice_offset),
        slice_length, plan.stages[stage].coefficient, partial.data());
  }
  return partial;
}

std::vector<uint8_t>
ExecuteRpPlan(const RpPlan &plan,
              const std::vector<std::vector<uint8_t>> &source_blocks) {
  ValidateInputs(plan, source_blocks);
  if (plan.slice_size == 0 || plan.slice_count == 0 ||
      plan.last_slice_size == 0)
    throw std::invalid_argument("RP plan slice geometry is invalid");
  std::vector<uint8_t> output(static_cast<size_t>(plan.block_size));
  uint64_t offset = 0;
  for (uint32_t slice = 0; slice < plan.slice_count; ++slice) {
    const size_t length =
        slice + 1 == plan.slice_count ? plan.last_slice_size : plan.slice_size;
    auto partial = ExecuteRpSlice(plan, source_blocks, offset, length);
    for (size_t i = 0; i < length; ++i)
      output[static_cast<size_t>(offset) + i] = partial[i];
    offset += length;
  }
  if (offset != plan.block_size)
    throw std::invalid_argument("RP plan slices do not cover block size");
  return output;
}

} // namespace RepairBoost
} // namespace ECProject
