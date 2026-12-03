#include "wise_code/parity_check.h"

#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>

namespace {
namespace GF16 = ECProject::WiseCode::GF16;
namespace P = ECProject::WiseCode::ParityCheck;
namespace S = ECProject::WiseCode::Structure;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename F>
void require_out_of_range(F action, const std::string& message) {
    try {
        action();
    } catch (const std::out_of_range&) {
        return;
    }
    throw std::runtime_error(message);
}

P::LambdaParameters make_UNVALIDATED_TEST_ONLY_parameters() {
    P::LambdaParameters result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        result[index] = GF16::pow(GF16::kGenerator, static_cast<std::uint32_t>(index));
    }
    return result;
}

const P::NumericSparseEntry& find_entry(const P::NumericParityCheck& matrix,
                                        std::size_t chunk, std::size_t row,
                                        std::size_t column) {
    const auto& entries = matrix.entries();
    const auto found = std::find_if(entries.begin(), entries.end(),
                                    [=](const P::NumericSparseEntry& entry) {
        return entry.structural.global_chunk == chunk &&
               entry.structural.sub_stripe_row == row &&
               entry.structural.subchunk_column == column;
    });
    require(found != entries.end(), "expected block entry missing");
    return *found;
}

void test_dimensions_and_vectors(const P::NumericParityCheck& matrix) {
    static_assert(P::kLambdaCount == 400U);
    static_assert(S::kBlockRows == 16U && S::kBlockColumns == 1600U);
    static_assert(S::kScalarRows == 64U && S::kScalarColumns == 1600U);
    require(matrix.parameters().size() == 400U, "parameter count mismatch");
    require(matrix.entries().size() == 2800U, "numeric block entry count mismatch");
    require(matrix.scalar_expanded_slots().size() == 11200U,
            "scalar expanded-slot count mismatch");

    for (const P::Element lambda : {P::Element{0U}, P::Element{1U}, P::Element{2U},
                                    P::Element{0x1234U}}) {
        const auto vector = P::coefficient_vector(lambda);
        require(vector[0] == GF16::kOne && vector[1] == lambda,
                "coefficient vector prefix mismatch");
        require(vector[2] == GF16::multiply(lambda, lambda), "lambda squared mismatch");
        require(vector[3] == GF16::pow(lambda, 3U), "lambda cubed mismatch");
    }
}

void test_numeric_fill(const P::NumericParityCheck& matrix,
                       const P::LambdaParameters& parameters) {
    for (const auto& entry : matrix.entries()) {
        const std::size_t expected_index =
            entry.structural.global_chunk * S::kM + entry.structural.parameter_slot;
        require(entry.parameter_index == expected_index, "A.3 parameter index mismatch");
        require(entry.lambda == parameters[expected_index], "scalar lambda mismatch");
        require(entry.coefficients == P::coefficient_vector(entry.lambda),
                "coefficient vector mismatch");
    }

    const auto& chunk0 = find_entry(matrix, 0U, 4U, 6U);
    require(chunk0.structural.parameter_slot == 2U && chunk0.parameter_index == 2U,
            "chunk 0 manual mapping mismatch");
    const auto& chunk4 = find_entry(matrix, 4U, 2U, 6U);
    require(chunk4.structural.parameter_slot == 1U && chunk4.parameter_index == 17U,
            "chunk 4 manual mapping mismatch");
    require(chunk0.parameter_index != chunk4.parameter_index,
            "different slots reused one parameter");
}

void test_collapsed_and_uniqueness(const P::NumericParityCheck& matrix) {
    const auto collapsed = matrix.entries_for_block_column(S::global_column(0U, 4U));
    require(collapsed.size() == 1U && collapsed[0].structural.sub_stripe_row == 4U,
            "collapsed block was emitted more than once");
    const auto slots = matrix.scalar_slots_for_column(S::global_column(0U, 4U));
    require(slots.size() == 4U, "collapsed block does not have four expanded slots");

    std::set<std::pair<std::size_t, std::size_t>> block_coordinates;
    std::tuple<std::size_t, std::size_t, std::size_t> previous_block{0U, 0U, 0U};
    bool first = true;
    for (const auto& entry : matrix.entries()) {
        const auto order = std::make_tuple(entry.structural.global_chunk,
                                           entry.structural.sub_stripe_row,
                                           entry.structural.global_column);
        require(first || previous_block <= order, "block entries are not stable-sorted");
        first = false;
        previous_block = order;
        require(block_coordinates.emplace(entry.structural.sub_stripe_row,
                                          entry.structural.global_column).second,
                "duplicate block coordinate");
    }

    std::set<std::pair<std::size_t, std::size_t>> scalar_coordinates;
    std::pair<std::size_t, std::size_t> previous_scalar{0U, 0U};
    first = true;
    for (const auto& slot : matrix.scalar_expanded_slots()) {
        const auto coordinate = std::make_pair(slot.scalar_row, slot.global_column);
        require(first || previous_scalar <= coordinate, "scalar slots are not stable-sorted");
        first = false;
        previous_scalar = coordinate;
        require(scalar_coordinates.emplace(coordinate).second, "duplicate scalar coordinate");
    }
}

void test_scalar_expansion(const P::NumericParityCheck& matrix) {
    for (const auto& entry : matrix.entries()) {
        for (std::size_t component = 0; component < S::kM; ++component) {
            const std::size_t scalar_row = S::kM * entry.structural.sub_stripe_row + component;
            require(matrix.coefficient_at(scalar_row, entry.structural.global_column) ==
                        entry.coefficients[component],
                    "scalar expansion value mismatch");
        }
    }
    require(matrix.coefficient_at(60U, S::global_column(0U, 0U)) == GF16::kZero,
            "absent scalar coordinate was not zero");
}

void test_siblings(const P::NumericParityCheck& matrix) {
    const auto lhs = matrix.entries_for_chunk(0U);
    const auto rhs = matrix.entries_for_chunk(8U);
    require(lhs.size() == rhs.size(), "sibling size mismatch");
    for (std::size_t index = 0; index < lhs.size(); ++index) {
        require(lhs[index].structural.sub_stripe_row == rhs[index].structural.sub_stripe_row &&
                    lhs[index].structural.subchunk_column == rhs[index].structural.subchunk_column &&
                    lhs[index].structural.parameter_slot == rhs[index].structural.parameter_slot,
                "sibling structure mismatch");
        require(rhs[index].parameter_index == lhs[index].parameter_index + 8U * S::kM,
                "sibling parameter index was not globally unfolded");
    }
}

void test_bounds(const P::NumericParityCheck& matrix) {
    require_out_of_range([&] { static_cast<void>(matrix.entries_for_chunk(100U)); },
                         "chunk bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.entries_for_block_row(16U)); },
                         "block row bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.entries_for_block_column(1600U)); },
                         "block column bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.scalar_slots_for_row(64U)); },
                         "scalar row query bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.scalar_slots_for_column(1600U)); },
                         "scalar column query bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.coefficient_at(64U, 0U)); },
                         "coefficient row bound missing");
    require_out_of_range([&] { static_cast<void>(matrix.coefficient_at(0U, 1600U)); },
                         "coefficient column bound missing");
}

}  // namespace

int main() {
    try {
        const auto parameters = make_UNVALIDATED_TEST_ONLY_parameters();
        const P::NumericParityCheck matrix(parameters);
        test_dimensions_and_vectors(matrix);
        test_numeric_fill(matrix, parameters);
        test_collapsed_and_uniqueness(matrix);
        test_scalar_expansion(matrix);
        test_siblings(matrix);
        test_bounds(matrix);
        std::cout << "WiseCode parity-check tests passed: 2800 blocks, 11200 expanded slots\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode parity-check test failure: " << error.what() << '\n';
        return 1;
    }
}
