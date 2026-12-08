#include "ppr_executor.h"

#include <utility>

namespace ECProject {
namespace {

uint8_t GfMultiplyByte(uint8_t a, uint8_t b) {
  uint8_t product = 0;
  while (b != 0) {
    if ((b & 1U) != 0) product ^= a;
    const bool high = (a & 0x80U) != 0;
    a <<= 1;
    if (high) a ^= 0x1dU;
    b >>= 1;
  }
  return product;
}

}  // namespace

bool PprGfMultiply(const std::vector<uint8_t> &input, uint8_t coefficient,
                   std::vector<uint8_t> &output) {
  if (input.empty() || coefficient == 0) return false;
  std::vector<uint8_t> result(input.size());
  for (size_t i = 0; i < input.size(); ++i)
    result[i] = GfMultiplyByte(coefficient, input[i]);
  output = std::move(result);
  return true;
}

bool PprXor(const std::vector<uint8_t> &left,
            const std::vector<uint8_t> &right,
            std::vector<uint8_t> &output) {
  if (left.empty() || left.size() != right.size()) return false;
  std::vector<uint8_t> result(left.size());
  for (size_t i = 0; i < left.size(); ++i) result[i] = left[i] ^ right[i];
  output = std::move(result);
  return true;
}

}  // namespace ECProject
