#pragma once

#include <array>
#include <cstddef>
#include <vector>

#ifndef WISE_CODE_N
#define WISE_CODE_N 100
#endif
#ifndef WISE_CODE_K
#define WISE_CODE_K 96
#endif
#ifndef WISE_CODE_M
#define WISE_CODE_M 4
#endif
#ifndef WISE_CODE_ALPHA
#define WISE_CODE_ALPHA 16
#endif
#ifndef WISE_CODE_B
#define WISE_CODE_B 2
#endif
#ifndef WISE_CODE_N_MSR
#define WISE_CODE_N_MSR 8
#endif

namespace ECProject::WiseCode::Structure {

inline constexpr std::size_t kN = WISE_CODE_N;
inline constexpr std::size_t kK = WISE_CODE_K;
inline constexpr std::size_t kM = WISE_CODE_M;
inline constexpr std::size_t kAlpha = WISE_CODE_ALPHA;
inline constexpr std::size_t kNMsr = WISE_CODE_N_MSR;
inline constexpr std::size_t kB = WISE_CODE_B;
static_assert(kM == kN - kK, "WiseCode requires M=N-K");
static_assert(kAlpha == kM * kM, "WiseCode requires Alpha=M*M");
static_assert(kB == 2U, "WiseCode currently requires B=2");
inline constexpr std::size_t kSelectedBlockRows = kAlpha / kM;
inline constexpr std::size_t kTemplatePositions = kB * kM;
inline constexpr std::size_t kBlockRows = kAlpha;
inline constexpr std::size_t kBlockColumns = kN * kAlpha;
inline constexpr std::size_t kScalarRows = kM * kAlpha;
inline constexpr std::size_t kScalarColumns = kBlockColumns;

struct ChunkPosition { std::size_t template_position; std::size_t s; std::size_t x; };
struct Base4Digits { std::size_t j1; std::size_t j0; };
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
