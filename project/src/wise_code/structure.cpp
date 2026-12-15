#include "wise_code/structure.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace ECProject::WiseCode::Structure {
namespace {

void validate_base4_index(std::size_t index) {
    if (index >= kAlpha) {
        throw std::out_of_range("base-M index must be in [0, " + std::to_string(kAlpha - 1U) + "]");
    }
}

void validate_digit_position(std::size_t s) {
    if (s >= kB) {
        throw std::out_of_range("base-M digit position must be in [0, " + std::to_string(kB - 1U) + "]");
    }
}

void validate_digit_value(std::size_t value) {
    if (value >= kM) {
        throw std::out_of_range("base-M digit value must be in [0, " + std::to_string(kM - 1U) + "]");
    }
}

}  // namespace

ChunkPosition chunk_position(std::size_t global_chunk) {
    if (global_chunk >= kN) {
        throw std::out_of_range("global chunk must be in [0, " + std::to_string(kN - 1U) + "]");
    }
    const std::size_t position = global_chunk % kTemplatePositions;
    return ChunkPosition{position, position / kM, position % kM};
}

Base4Digits decode_base4(std::size_t index) {
    validate_base4_index(index);
    return Base4Digits{index / kM, index % kM};
}

std::size_t encode_base4(Base4Digits digits) {
    validate_digit_value(digits.j1);
    validate_digit_value(digits.j0);
    return kM * digits.j1 + digits.j0;
}

std::size_t digit(std::size_t index, std::size_t s) {
    const Base4Digits digits = decode_base4(index);
    validate_digit_position(s);
    return s == 0U ? digits.j0 : digits.j1;
}

std::size_t replace_digit(std::size_t index, std::size_t s, std::size_t value) {
    Base4Digits digits = decode_base4(index);
    validate_digit_position(s);
    validate_digit_value(value);
    if (s == 0U) {
        digits.j0 = value;
    } else {
        digits.j1 = value;
    }
    return encode_base4(digits);
}

std::size_t global_column(std::size_t global_chunk, std::size_t subchunk_column) {
    if (global_chunk >= kN) {
        throw std::out_of_range("global chunk must be in [0, " + std::to_string(kN - 1U) + "]");
    }
    validate_base4_index(subchunk_column);
    return global_chunk * kAlpha + subchunk_column;
}

StructuralSpcm::StructuralSpcm() {
    entries_.reserve(kN * kAlpha * (2U * kM - 1U) / kM);
    for (std::size_t chunk = 0; chunk < kN; ++chunk) {
        const ChunkPosition position = chunk_position(chunk);
        for (std::size_t column = 0; column < kAlpha; ++column) {
            const std::size_t slot = digit(column, position.s);
            const std::size_t column_index = global_column(chunk, column);
            entries_.push_back(SparseEntry{chunk, column, column, slot, column_index});
            const std::size_t second_row = replace_digit(column, position.s, position.x);
            if (second_row != column) {
                entries_.push_back(SparseEntry{
                    chunk, column, second_row, slot, column_index});
            }
        }
    }
    std::sort(entries_.begin(), entries_.end(), [](const SparseEntry& lhs, const SparseEntry& rhs) {
        if (lhs.global_chunk != rhs.global_chunk) {
            return lhs.global_chunk < rhs.global_chunk;
        }
        if (lhs.sub_stripe_row != rhs.sub_stripe_row) {
            return lhs.sub_stripe_row < rhs.sub_stripe_row;
        }
        return lhs.subchunk_column < rhs.subchunk_column;
    });
}

std::vector<SparseEntry> StructuralSpcm::entries_for_chunk(std::size_t global_chunk_value) const {
    if (global_chunk_value >= kN) {
        throw std::out_of_range("global chunk must be in [0, " + std::to_string(kN - 1U) + "]");
    }
    std::vector<SparseEntry> result;
    std::copy_if(entries_.begin(), entries_.end(), std::back_inserter(result),
                 [global_chunk_value](const SparseEntry& entry) {
                     return entry.global_chunk == global_chunk_value;
                 });
    return result;
}

std::vector<SparseEntry> StructuralSpcm::entries_for_row(std::size_t sub_stripe_row) const {
    validate_base4_index(sub_stripe_row);
    std::vector<SparseEntry> result;
    std::copy_if(entries_.begin(), entries_.end(), std::back_inserter(result),
                 [sub_stripe_row](const SparseEntry& entry) {
                     return entry.sub_stripe_row == sub_stripe_row;
                 });
    return result;
}

std::vector<SparseEntry> StructuralSpcm::entries_for_column(std::size_t global_column_value) const {
    if (global_column_value >= kBlockColumns) {
        throw std::out_of_range("global column must be in [0, " + std::to_string(kBlockColumns - 1U) + "]");
    }
    std::vector<SparseEntry> result;
    std::copy_if(entries_.begin(), entries_.end(), std::back_inserter(result),
                 [global_column_value](const SparseEntry& entry) {
                     return entry.global_column == global_column_value;
                 });
    return result;
}

}  // namespace ECProject::WiseCode::Structure
