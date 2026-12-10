#include "ppr_executor.h"

#include <galois.h>

#include <cstring>
#include <limits>
#include <mutex>
#include <utility>

namespace ECProject {
namespace {

bool Gf8RegionMultiply(const std::vector<uint8_t> &input,
                       uint8_t coefficient, uint8_t *output) {
  if (input.empty() || coefficient == 0 || output == nullptr ||
      input.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
    return false;
  static std::once_flag initialized;
  static bool initialization_succeeded = false;
  std::call_once(initialized, [] {
    galois_init_default_field(8);
    initialization_succeeded = galois_get_field_ptr(8) != nullptr;
  });
  if (!initialization_succeeded) return false;
  const auto source_address = reinterpret_cast<uintptr_t>(input.data());
  const auto output_address = reinterpret_cast<uintptr_t>(output);
  if (((source_address ^ output_address) & 0x0fU) == 0) {
    galois_w08_region_multiply(
        reinterpret_cast<char *>(const_cast<uint8_t *>(input.data())),
        coefficient, static_cast<int>(input.size()),
        reinterpret_cast<char *>(output), 0);
  } else {
    std::vector<uint8_t> aligned_result(input.size());
    galois_w08_region_multiply(
        reinterpret_cast<char *>(const_cast<uint8_t *>(input.data())),
        coefficient, static_cast<int>(input.size()),
        reinterpret_cast<char *>(aligned_result.data()), 0);
    std::memcpy(output, aligned_result.data(), aligned_result.size());
  }
  return true;
}

}  // namespace

bool PprGfMultiply(const std::vector<uint8_t> &input, uint8_t coefficient,
                   std::vector<uint8_t> &output) {
  if (input.empty() || coefficient == 0) return false;
  std::vector<uint8_t> result(input.size());
  if (!Gf8RegionMultiply(input, coefficient, result.data())) return false;
  output = std::move(result);
  return true;
}

bool PprGfMultiplyTwoOutputs(
    const std::vector<uint8_t> &input,
    const std::array<uint8_t, 2> &coefficients,
    std::vector<uint8_t> &output) {
  if (input.empty() || (coefficients[0] == 0 && coefficients[1] == 0) ||
      input.size() > kPprMaxPayloadSize / 2)
    return false;
  std::vector<uint8_t> result(input.size() * 2, 0);
  for (size_t output_index = 0; output_index < coefficients.size();
       ++output_index) {
    const uint8_t coefficient = coefficients[output_index];
    if (coefficient == 0) continue;
    const size_t offset = output_index * input.size();
    if (!Gf8RegionMultiply(input, coefficient, result.data() + offset))
      return false;
  }
  output = std::move(result);
  return true;
}

bool PprXorInPlace(std::vector<uint8_t> &destination,
                   const std::vector<uint8_t> &source) {
  if (destination.empty() || destination.size() != source.size()) return false;
  galois_region_xor(
      reinterpret_cast<char *>(const_cast<uint8_t *>(source.data())),
      reinterpret_cast<char *>(destination.data()),
      static_cast<int>(destination.size()));
  return true;
}

bool PprXor(const std::vector<uint8_t> &left,
            const std::vector<uint8_t> &right,
            std::vector<uint8_t> &output) {
  if (left.empty() || left.size() != right.size()) return false;
  std::vector<uint8_t> result(left);
  if (!PprXorInPlace(result, right)) return false;
  output = std::move(result);
  return true;
}

}  // namespace ECProject
