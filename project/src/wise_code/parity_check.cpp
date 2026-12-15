#include "wise_code/parity_check.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace ECProject::WiseCode::ParityCheck {
namespace {

template <typename Entry, typename Predicate>
std::vector<Entry> select_entries(const std::vector<Entry>& source, Predicate predicate) {
    std::vector<Entry> result;
    std::copy_if(source.begin(), source.end(), std::back_inserter(result), predicate);
    return result;
}

void validate_chunk(std::size_t chunk) {
    if (chunk >= Structure::kN) {
        throw std::out_of_range("global chunk must be in [0, " + std::to_string(Structure::kN - 1U) + "]");
    }
}

void validate_block_row(std::size_t row) {
    if (row >= Structure::kBlockRows) {
        throw std::out_of_range("block row must be in [0, " + std::to_string(Structure::kBlockRows - 1U) + "]");
    }
}

void validate_scalar_row(std::size_t row) {
    if (row >= Structure::kScalarRows) {
        throw std::out_of_range("scalar row must be in [0, " + std::to_string(Structure::kScalarRows - 1U) + "]");
    }
}

void validate_column(std::size_t column) {
    if (column >= Structure::kBlockColumns) {
        throw std::out_of_range("global column must be in [0, " + std::to_string(Structure::kBlockColumns - 1U) + "]");
    }
}

}  // namespace

CoefficientVector coefficient_vector(Element lambda) noexcept {
    CoefficientVector result{};
    Element power = GF16::kOne;
    for (auto& coefficient : result) {
        coefficient = power;
        power = GF16::multiply(power, lambda);
    }
    return result;
}

NumericParityCheck::NumericParityCheck(const LambdaParameters& parameters)
    : parameters_(parameters) {
    const Structure::StructuralSpcm structural;
    entries_.reserve(structural.entries().size());
    for (const auto& entry : structural.entries()) {
        const std::size_t parameter_index =
            entry.global_chunk * Structure::kM + entry.parameter_slot;
        const Element lambda = parameters_[parameter_index];
        entries_.push_back(NumericSparseEntry{
            entry, parameter_index, lambda, coefficient_vector(lambda)});
    }
    std::stable_sort(entries_.begin(), entries_.end(),
                     [](const NumericSparseEntry& lhs, const NumericSparseEntry& rhs) {
        if (lhs.structural.global_chunk != rhs.structural.global_chunk) {
            return lhs.structural.global_chunk < rhs.structural.global_chunk;
        }
        if (lhs.structural.sub_stripe_row != rhs.structural.sub_stripe_row) {
            return lhs.structural.sub_stripe_row < rhs.structural.sub_stripe_row;
        }
        return lhs.structural.global_column < rhs.structural.global_column;
    });

    scalar_expanded_slots_.reserve(entries_.size() * Structure::kM);
    for (const auto& entry : entries_) {
        for (std::size_t component = 0; component < Structure::kM; ++component) {
            scalar_expanded_slots_.push_back(ScalarExpandedSlot{
                Structure::kM * entry.structural.sub_stripe_row + component,
                entry.structural.global_column,
                entry.structural.sub_stripe_row,
                component,
                entry.coefficients[component],
            });
        }
    }
    std::stable_sort(scalar_expanded_slots_.begin(), scalar_expanded_slots_.end(),
                     [](const ScalarExpandedSlot& lhs, const ScalarExpandedSlot& rhs) {
        if (lhs.scalar_row != rhs.scalar_row) {
            return lhs.scalar_row < rhs.scalar_row;
        }
        return lhs.global_column < rhs.global_column;
    });
}

std::vector<NumericSparseEntry> NumericParityCheck::entries_for_chunk(
    std::size_t global_chunk) const {
    validate_chunk(global_chunk);
    return select_entries(entries_, [global_chunk](const NumericSparseEntry& entry) {
        return entry.structural.global_chunk == global_chunk;
    });
}

std::vector<NumericSparseEntry> NumericParityCheck::entries_for_block_row(
    std::size_t block_row) const {
    validate_block_row(block_row);
    return select_entries(entries_, [block_row](const NumericSparseEntry& entry) {
        return entry.structural.sub_stripe_row == block_row;
    });
}

std::vector<NumericSparseEntry> NumericParityCheck::entries_for_block_column(
    std::size_t global_column) const {
    validate_column(global_column);
    return select_entries(entries_, [global_column](const NumericSparseEntry& entry) {
        return entry.structural.global_column == global_column;
    });
}

std::vector<ScalarExpandedSlot> NumericParityCheck::scalar_slots_for_row(
    std::size_t scalar_row) const {
    validate_scalar_row(scalar_row);
    return select_entries(scalar_expanded_slots_, [scalar_row](const ScalarExpandedSlot& slot) {
        return slot.scalar_row == scalar_row;
    });
}

std::vector<ScalarExpandedSlot> NumericParityCheck::scalar_slots_for_column(
    std::size_t global_column) const {
    validate_column(global_column);
    return select_entries(scalar_expanded_slots_,
                          [global_column](const ScalarExpandedSlot& slot) {
        return slot.global_column == global_column;
    });
}

Element NumericParityCheck::coefficient_at(std::size_t scalar_row,
                                           std::size_t global_column) const {
    validate_scalar_row(scalar_row);
    validate_column(global_column);
    const auto position = std::lower_bound(
        scalar_expanded_slots_.begin(), scalar_expanded_slots_.end(),
        std::pair<std::size_t, std::size_t>{scalar_row, global_column},
        [](const ScalarExpandedSlot& slot, const auto& coordinate) {
            return std::pair<std::size_t, std::size_t>{slot.scalar_row, slot.global_column} <
                   coordinate;
        });
    if (position == scalar_expanded_slots_.end() || position->scalar_row != scalar_row ||
        position->global_column != global_column) {
        return GF16::kZero;
    }
    return position->value;
}

}  // namespace ECProject::WiseCode::ParityCheck
