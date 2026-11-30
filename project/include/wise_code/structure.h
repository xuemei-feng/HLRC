#pragma once

#include <array>
#include <cstddef>
#include <vector>

namespace ECProject::WiseCode::Structure {

inline constexpr std::size_t kN = 100U;
inline constexpr std::size_t kK = 96U;
inline constexpr std::size_t kM = 4U;
inline constexpr std::size_t kAlpha = 16U;
inline constexpr std::size_t kNMsr = 8U;
inline constexpr std::size_t kB = 2U;
inline constexpr std::size_t kTemplatePositions = kB * kM;
inline constexpr std::size_t kBlockRows = kAlpha;
inline constexpr std::size_t kBlockColumns = kN * kAlpha;
inline constexpr std::size_t kScalarRows = kM * kAlpha;
inline constexpr std::size_t kScalarColumns = kBlockColumns;

struct ChunkPosition {
    std::size_t template_position;
    std::size_t s;
    std::size_t x;
};

struct Base4Digits {
    std::size_t j1;
    std::size_t j0;
};

struct SparseEntry {
    std::size_t global_chunk;
    std::size_t subchunk_column;
    std::size_t sub_stripe_row;
    std::size_t parameter_slot;
    std::size_t global_column;
};

ChunkPosition chunk_position(std::size_t global_chunk);
Base4Digits decode_base4(std::size_t index);
std::size_t encode_base4(Base4Digits digits);
std::size_t digit(std::size_t index, std::size_t s);
std::size_t replace_digit(std::size_t index, std::size_t s, std::size_t value);
std::size_t global_column(std::size_t global_chunk, std::size_t subchunk_column);

class StructuralSpcm {
public:
    StructuralSpcm();

    const std::vector<SparseEntry>& entries() const noexcept { return entries_; }
    std::vector<SparseEntry> entries_for_chunk(std::size_t global_chunk) const;
    std::vector<SparseEntry> entries_for_row(std::size_t sub_stripe_row) const;
    std::vector<SparseEntry> entries_for_column(std::size_t global_column) const;

private:
    std::vector<SparseEntry> entries_;
};

}  // namespace ECProject::WiseCode::Structure
