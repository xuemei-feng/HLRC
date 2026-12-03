#pragma once

#include "wise_code/coefficient_artifact.h"
#include "wise_code/linear_algebra.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ECProject::WiseCode::ReferenceCodec {

using Element = GF16::Element;
using Chunk = std::array<Element, Structure::kAlpha>;
using DataChunks = std::array<Chunk, Structure::kK>;
using ParityChunks = std::array<Chunk, Structure::kN - Structure::kK>;
using CodewordChunks = std::array<Chunk, Structure::kN>;
using ByteChunk = std::vector<std::uint8_t>;
using DataByteChunks = std::vector<ByteChunk>;
using ParityByteChunks = std::vector<ByteChunk>;
using Syndrome = std::array<Element, Structure::kScalarRows>;

class Encoder {
public:
    explicit Encoder(const std::string& artifact_path);

    ParityChunks encode(const DataChunks& data) const;
    ParityByteChunks encode_bytes(const DataByteChunks& data) const;
    Syndrome syndrome(const DataChunks& data, const ParityChunks& parity) const;
    bool verify_codeword(const DataChunks& data, const ParityChunks& parity) const;

    const LinearAlgebra::Matrix& parity_matrix() const noexcept { return parity_matrix_; }
    const LinearAlgebra::Matrix& parity_inverse() const noexcept { return parity_inverse_; }
    std::size_t inverse_build_count_for_test() const noexcept { return inverse_build_count_; }

private:
    explicit Encoder(const CoefficientArtifact::Artifact& loader_validated_artifact);
    std::vector<Element> data_rhs(const DataChunks& data) const;

    ParityCheck::NumericParityCheck parity_check_;
    LinearAlgebra::Matrix parity_matrix_;
    LinearAlgebra::Matrix parity_inverse_;
    std::size_t inverse_build_count_ = 0U;
};

}  // namespace ECProject::WiseCode::ReferenceCodec
