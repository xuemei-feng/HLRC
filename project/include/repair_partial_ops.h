#ifndef REPAIR_PARTIAL_OPS_H
#define REPAIR_PARTIAL_OPS_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ECProject {

uint8_t RepairGfMultiplyByte(uint8_t value, uint8_t coefficient);
void RepairGfMultiplyBuffer(const uint8_t *input, size_t size,
                            uint8_t coefficient, uint8_t *output);
void RepairGfMultiplyXorAccumulate(const uint8_t *input, size_t size,
                                   uint8_t coefficient, uint8_t *output);
std::vector<uint8_t> RepairGfMultiplyBuffer(const std::vector<uint8_t> &input,
                                            uint8_t coefficient);

} // namespace ECProject

#endif
