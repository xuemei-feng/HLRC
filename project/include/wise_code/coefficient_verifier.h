#pragma once
#include "wise_code/parity_check.h"
#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>
namespace ECProject::WiseCode::CoefficientVerifier {
using Element = GF16::Element;
using Quad = std::array<std::size_t, 4>;
using Matrix16 = std::array<Element, 256>;
using Matrix64 = std::array<Element, 4096>;
inline constexpr std::size_t kGroup0Combinations = 270725U;
inline constexpr std::size_t kGroup1Combinations = 194580U;
inline constexpr std::size_t kTotalCombinations = 465305U;
#ifdef WISE_CODE_FAIR_106
inline constexpr const char* kVerificationScope = "all_single_chunk_repair_matrices";
#else
inline constexpr const char* kVerificationScope = "all_intra_group_four_chunk";
#endif
struct ValidationOptions {
    std::optional<std::size_t> limit;
    bool stop_on_failure = true;
    std::function<void(std::size_t, std::size_t)> progress;
};
struct ValidationSummary {
    std::size_t checked = 0;
    std::array<std::size_t, 2> group_checked{0, 0};
    std::optional<Quad> first_failing_quad;
    bool validated = false;
    bool complete = false;
    std::string verification_scope = kVerificationScope;
    std::string machine_assurance = "Exhaustive deterministic rank evaluation of every in-scope quadruple";
    std::string theorem_assurance = "No paper theorem or Appendix A.6 implication is asserted by this result";
};
const std::vector<std::size_t>& group_chunks(std::size_t s);
bool validate_distinct(const ParityCheck::LambdaParameters& parameters) noexcept;
Element fast_multiply(Element lhs, Element rhs) noexcept;
Element fast_inverse(Element value);
std::size_t rank16(Matrix16 matrix) noexcept;
std::size_t rank64(Matrix64 matrix) noexcept;
Matrix16 representative_matrix(const ParityCheck::LambdaParameters& parameters, const Quad& chunks);
Matrix16 representative_matrix(const ParityCheck::NumericParityCheck& parity_check, const Quad& chunks);
Matrix64 erased_matrix(const ParityCheck::NumericParityCheck& parity_check, const Quad& chunks);
ValidationSummary verify(const ParityCheck::LambdaParameters& parameters,
                         const ValidationOptions& options = {});
}  // namespace ECProject::WiseCode::CoefficientVerifier
