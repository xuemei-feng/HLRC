#include "repair_partial_ops.h"

#include <stdexcept>

namespace ECProject {

uint8_t RepairGfMultiplyByte(uint8_t value, uint8_t coefficient) {
  uint8_t product = 0;
  while (coefficient != 0) {
    if ((coefficient & 1U) != 0)
      product ^= value;
    const bool high = (value & 0x80U) != 0;
    value <<= 1;
    if (high)
      value ^= 0x1dU;
    coefficient >>= 1;
  }
  return product;
}

void RepairGfMultiplyBuffer(const uint8_t *input, size_t size,
                            uint8_t coefficient, uint8_t *output) {
  if ((size != 0 && (!input || !output)) || coefficient == 0)
    throw std::invalid_argument("invalid GF multiply buffer arguments");
  for (size_t i = 0; i < size; ++i)
    output[i] = RepairGfMultiplyByte(input[i], coefficient);
}

void RepairGfMultiplyXorAccumulate(const uint8_t *input, size_t size,
                                   uint8_t coefficient, uint8_t *output) {
  if ((size != 0 && (!input || !output)) || coefficient == 0)
    throw std::invalid_argument("invalid GF accumulate buffer arguments");
  for (size_t i = 0; i < size; ++i)
    output[i] ^= RepairGfMultiplyByte(input[i], coefficient);
}

std::vector<uint8_t> RepairGfMultiplyBuffer(const std::vector<uint8_t> &input,
                                            uint8_t coefficient) {
  std::vector<uint8_t> output(input.size());
  RepairGfMultiplyBuffer(input.data(), input.size(), coefficient,
                         output.data());
  return output;
}

} // namespace ECProject
