#include "wise_code/structure.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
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

void test_constants_and_dimensions() {
    static_assert(S::kN == 100U && S::kK == 96U && S::kM == 4U);
    static_assert(S::kAlpha == 16U && S::kNMsr == 8U && S::kB == 2U);
    static_assert(S::kBlockRows == 16U && S::kBlockColumns == 1600U);
    static_assert(S::kScalarRows == 64U && S::kScalarColumns == 1600U);
}

void test_chunk_positions() {
    const std::array<std::tuple<std::size_t, std::size_t, std::size_t, std::size_t>, 8> cases{{
        {0U, 0U, 0U, 0U}, {3U, 3U, 0U, 3U}, {4U, 4U, 1U, 0U}, {7U, 7U, 1U, 3U},
        {8U, 0U, 0U, 0U}, {95U, 7U, 1U, 3U}, {96U, 0U, 0U, 0U}, {99U, 3U, 0U, 3U}}};
    for (const auto& [chunk, p, s, x] : cases) {
        const auto actual = S::chunk_position(chunk);
        require(actual.template_position == p && actual.s == s && actual.x == x,
                "chunk position mismatch");
    }
    for (std::size_t chunk = 0; chunk < S::kN; ++chunk) {
        const auto position = S::chunk_position(chunk);
        require(position.template_position == chunk % 8U, "template modulo mismatch");
        if (chunk + 8U < S::kN) {
            const auto sibling = S::chunk_position(chunk + 8U);
            require(position.s == sibling.s && position.x == sibling.x,
                    "sibling template mismatch");
        }
    }
    require_out_of_range([] { static_cast<void>(S::chunk_position(100U)); },
                         "logical chunk 100 was accepted");
}

void test_base4_helpers() {
    for (std::size_t index = 0; index < 16U; ++index) {
        const auto digits = S::decode_base4(index);
        require(S::encode_base4(digits) == index, "base-4 round trip failed");
        require(S::digit(index, 0U) == index % 4U, "low digit mismatch");
        require(S::digit(index, 1U) == index / 4U, "high digit mismatch");
    }
    const auto six = S::decode_base4(6U);
    require(six.j1 == 1U && six.j0 == 2U, "known decode example failed");
    require(S::encode_base4({3U, 1U}) == 13U, "known encode example failed");
    require(S::replace_digit(6U, 0U, 3U) == 7U, "low replacement failed");
    require(S::replace_digit(6U, 1U, 3U) == 14U, "high replacement failed");
    require_out_of_range([] { static_cast<void>(S::decode_base4(16U)); }, "index bound missing");
    require_out_of_range([] { static_cast<void>(S::digit(0U, 2U)); }, "digit position bound missing");
    require_out_of_range([] { static_cast<void>(S::replace_digit(0U, 0U, 4U)); },
                         "digit value bound missing");
}

std::set<std::size_t> rows_for(const S::StructuralSpcm& matrix, std::size_t chunk,
                               std::size_t column) {
    std::set<std::size_t> rows;
    for (const auto& entry : matrix.entries_for_column(S::global_column(chunk, column))) {
        rows.insert(entry.sub_stripe_row);
    }
    return rows;
}

void test_manual_references(const S::StructuralSpcm& matrix) {
    require(rows_for(matrix, 0U, 6U) == std::set<std::size_t>({4U, 6U}),
            "chunk 0 low-digit mapping failed");
    require(rows_for(matrix, 0U, 4U) == std::set<std::size_t>({4U}),
            "chunk 0 collapsed mapping failed");
    require(rows_for(matrix, 4U, 6U) == std::set<std::size_t>({2U, 6U}),
            "chunk 4 high-digit mapping failed");
    require(rows_for(matrix, 4U, 2U) == std::set<std::size_t>({2U}),
            "chunk 4 collapsed mapping failed");
}

void test_counts_uniqueness_and_columns(const S::StructuralSpcm& matrix) {
    require(matrix.entries().size() == 2800U, "total unique entry count mismatch");
    std::set<std::pair<std::size_t, std::size_t>> coordinates;
    for (const auto& entry : matrix.entries()) {
        require(entry.global_chunk < 100U && entry.subchunk_column < 16U,
                "entry coordinate out of range");
        require(entry.sub_stripe_row < 16U && entry.parameter_slot < 4U,
                "entry metadata out of range");
        require(entry.global_column == entry.global_chunk * 16U + entry.subchunk_column,
                "global column encoding mismatch");
        require(coordinates.emplace(entry.sub_stripe_row, entry.global_column).second,
                "duplicate row/column entry");
    }
    require(coordinates.size() == 2800U, "coordinate uniqueness mismatch");

    for (std::size_t chunk = 0; chunk < 100U; ++chunk) {
        require(matrix.entries_for_chunk(chunk).size() == 28U, "per-chunk count mismatch");
        const auto position = S::chunk_position(chunk);
        for (std::size_t column = 0; column < 16U; ++column) {
            const auto entries = matrix.entries_for_column(S::global_column(chunk, column));
            const std::size_t expected = S::digit(column, position.s) == position.x ? 1U : 2U;
            require(entries.size() == expected, "per-column incidence count mismatch");
            for (const auto& entry : entries) {
                require(entry.parameter_slot == S::digit(column, position.s),
                        "parameter slot mismatch");
            }
        }
    }
    require(S::global_column(99U, 15U) == 1599U, "last global column mismatch");
    require_out_of_range([] { static_cast<void>(S::global_column(100U, 0U)); },
                         "global chunk bound missing");
    require_out_of_range([] { static_cast<void>(S::global_column(0U, 16U)); },
                         "subchunk bound missing");
}

void test_lemma_a1(const S::StructuralSpcm& matrix) {
    for (std::size_t chunk = 0; chunk < 100U; ++chunk) {
        const auto position = S::chunk_position(chunk);
        for (std::size_t row = 0; row < 16U; ++row) {
            std::set<std::size_t> actual_columns;
            for (const auto& entry : matrix.entries_for_chunk(chunk)) {
                if (entry.sub_stripe_row == row) {
                    actual_columns.insert(entry.subchunk_column);
                    require(entry.parameter_slot == S::digit(entry.subchunk_column, position.s),
                            "Lemma A.1 slot mismatch");
                }
            }
            std::set<std::size_t> expected_columns;
            if (S::digit(row, position.s) == position.x) {
                for (std::size_t t = 0; t < 4U; ++t) {
                    expected_columns.insert(S::replace_digit(row, position.s, t));
                }
            } else {
                expected_columns.insert(row);
            }
            require(actual_columns == expected_columns, "Lemma A.1 row structure mismatch");
        }
    }
}

void test_template_unfolding(const S::StructuralSpcm& matrix) {
    for (std::size_t chunk = 0; chunk + 8U < 100U; ++chunk) {
        const auto lhs = matrix.entries_for_chunk(chunk);
        const auto rhs = matrix.entries_for_chunk(chunk + 8U);
        require(lhs.size() == rhs.size(), "sibling incidence size mismatch");
        for (std::size_t i = 0; i < lhs.size(); ++i) {
            require(lhs[i].subchunk_column == rhs[i].subchunk_column &&
                        lhs[i].sub_stripe_row == rhs[i].sub_stripe_row &&
                        lhs[i].parameter_slot == rhs[i].parameter_slot,
                    "sibling local structure mismatch");
            require(lhs[i].global_chunk != rhs[i].global_chunk &&
                        lhs[i].global_column != rhs[i].global_column,
                    "sibling global identity was reused");
        }
    }
    require(matrix.entries_for_chunk(96U).size() == 28U &&
                matrix.entries_for_chunk(99U).size() == 28U,
            "tail chunks missing");
    require_out_of_range([&matrix] { static_cast<void>(matrix.entries_for_chunk(100U)); },
                         "tail truncation missing");
    require_out_of_range([&matrix] { static_cast<void>(matrix.entries_for_row(16U)); },
                         "row query bound missing");
    require_out_of_range([&matrix] { static_cast<void>(matrix.entries_for_column(1600U)); },
                         "column query bound missing");
}

}  // namespace

int main() {
    try {
        test_constants_and_dimensions();
        test_chunk_positions();
        test_base4_helpers();
        const S::StructuralSpcm matrix;
        test_manual_references(matrix);
        test_counts_uniqueness_and_columns(matrix);
        test_lemma_a1(matrix);
        test_template_unfolding(matrix);
        std::cout << "WiseCode structure tests passed: 2800 structural incidences\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode structure test failure: " << error.what() << '\n';
        return 1;
    }
}
