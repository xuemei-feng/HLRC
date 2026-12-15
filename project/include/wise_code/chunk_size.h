#pragma once

#include "wise_code/structure.h"

#include <cstddef>
#include <stdexcept>

namespace ECProject::WiseCode {

inline constexpr std::size_t kDefaultLogicalChunkBytes = 16U * 1024U * 1024U;
inline constexpr std::size_t kChunkAlignmentBytes = Structure::kAlpha * 2U;

constexpr std::size_t padded_chunk_bytes(std::size_t logical_bytes) {
    return logical_bytes == 0U
        ? 0U
        : ((logical_bytes + kChunkAlignmentBytes - 1U) / kChunkAlignmentBytes) *
              kChunkAlignmentBytes;
}

inline constexpr std::size_t kDefaultEncodedChunkBytes =
    padded_chunk_bytes(kDefaultLogicalChunkBytes);

constexpr std::size_t padding_bytes(std::size_t logical_bytes) {
    return padded_chunk_bytes(logical_bytes) - logical_bytes;
}

inline void validate_chunk_bytes(std::size_t logical_bytes,
                                 std::size_t encoded_bytes) {
    if (logical_bytes == 0U || encoded_bytes != padded_chunk_bytes(logical_bytes)) {
        throw std::invalid_argument(
            "chunk bytes must equal round_up(logical chunk bytes, alpha * 2)");
    }
}

}  // namespace ECProject::WiseCode
