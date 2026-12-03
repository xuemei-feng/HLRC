#pragma once

#include "wise_code/gf16.h"
#include "wise_code/structure.h"

#include <array>
#include <cstddef>
#include <vector>

namespace ECProject::WiseCode::ParityCheck {

using Element = GF16::Element;
inline constexpr std::size_t kLambdaCount = Structure::kN * Structure::kM;
using LambdaParameters = std::array<Element, kLambdaCount>;
using CoefficientVector = std::array<Element, Structure::kM>;

CoefficientVector coefficient_vector(Element lambda) noexcept;

struct NumericSparseEntry {
    Structure::SparseEntry structural;
    std::size_t parameter_index;
    Element lambda;
    CoefficientVector coefficients;
};

// A scalar-expanded slot is retained for every vector component, including zero values.
// Consequently this list is not a mathematical nonzero-entry list.
struct ScalarExpandedSlot {
    std::size_t scalar_row;
    std::size_t global_column;
    std::size_t block_row;
    std::size_t component;
    Element value;
};

class NumericParityCheck {
public:
    explicit NumericParityCheck(const LambdaParameters& parameters);

    const LambdaParameters& parameters() const noexcept { return parameters_; }
    const std::vector<NumericSparseEntry>& entries() const noexcept { return entries_; }
    const std::vector<ScalarExpandedSlot>& scalar_expanded_slots() const noexcept {
        return scalar_expanded_slots_;
    }

    std::vector<NumericSparseEntry> entries_for_chunk(std::size_t global_chunk) const;
    std::vector<NumericSparseEntry> entries_for_block_row(std::size_t block_row) const;
    std::vector<NumericSparseEntry> entries_for_block_column(std::size_t global_column) const;
    std::vector<ScalarExpandedSlot> scalar_slots_for_row(std::size_t scalar_row) const;
    std::vector<ScalarExpandedSlot> scalar_slots_for_column(std::size_t global_column) const;

    Element coefficient_at(std::size_t scalar_row, std::size_t global_column) const;

private:
    LambdaParameters parameters_;
    std::vector<NumericSparseEntry> entries_;
    std::vector<ScalarExpandedSlot> scalar_expanded_slots_;
};

}  // namespace ECProject::WiseCode::ParityCheck
