#pragma once

#include "wise_code/reference_codec.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace ECProject::WiseCode::ReferenceDecoder {

using PartialCodeword = std::array<std::optional<ReferenceCodec::Chunk>, Structure::kN>;
using RecoveredChunks = std::vector<ReferenceCodec::Chunk>;
using PartialByteCodeword =
    std::array<std::optional<std::vector<std::uint8_t>>, Structure::kN>;

class Decoder {
public:
    explicit Decoder(const std::string& artifact_path);
    RecoveredChunks decode(const PartialCodeword& partial,
                           const std::vector<std::size_t>& lost) const;
    std::vector<std::vector<std::uint8_t>> decode_bytes(
        const PartialByteCodeword& partial, const std::vector<std::size_t>& lost) const;

private:
    ParityCheck::NumericParityCheck parity_check_;
};

}  // namespace ECProject::WiseCode::ReferenceDecoder
