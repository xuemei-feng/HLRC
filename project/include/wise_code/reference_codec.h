#pragma once

#include "wise_code/coefficient_artifact.h"
#include "wise_code/linear_algebra.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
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

struct BulkByteView {
    const std::uint8_t* data;
    std::size_t size;
};
using BulkDataReader = std::function<BulkByteView(std::size_t, std::size_t)>;

class Encoder {
public:
    explicit Encoder(const std::string& artifact_path);

    ParityChunks encode(const DataChunks& data) const;
    ParityByteChunks encode_bytes(const DataByteChunks& data) const;
    ParityByteChunks encode_bulk_bytes_with_reader(
        std::size_t symbols_per_subchunk, const BulkDataReader& reader,
        std::size_t workers = 16U) const;
    Syndrome syndrome(const DataChunks& data, const ParityChunks& parity) const;
    bool verify_codeword(const DataChunks& data, const ParityChunks& parity) const;

    const LinearAlgebra::Matrix& parity_matrix() const noexcept { return parity_matrix_; }
    const LinearAlgebra::Matrix& parity_inverse() const noexcept { return parity_inverse_; }
    std::size_t inverse_build_count_for_test() const noexcept { return inverse_build_count_; }

private:
    explicit Encoder(const CoefficientArtifact::Artifact& loader_validated_artifact);
    std::vector<Element> data_rhs(const DataChunks& data) const;
    std::array<std::vector<std::pair<std::size_t, Element>>,
               Structure::kScalarRows> bulk_coefficients_;

    ParityCheck::NumericParityCheck parity_check_;
    LinearAlgebra::Matrix parity_matrix_;
    LinearAlgebra::Matrix parity_inverse_;
    std::size_t inverse_build_count_ = 0U;
};

}  // namespace ECProject::WiseCode::ReferenceCodec
