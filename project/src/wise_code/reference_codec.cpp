#include "wise_code/reference_codec.h"

#include <algorithm>
#include <stdexcept>

namespace ECProject::WiseCode::ReferenceCodec {
namespace {

constexpr std::size_t kParityChunks = Structure::kN - Structure::kK;
constexpr std::size_t kDataColumns = Structure::kK * Structure::kAlpha;
constexpr std::size_t kChunkBytes = Structure::kAlpha * GF16::kSerializedElementSize;

LinearAlgebra::Matrix extract_parity_matrix(const ParityCheck::NumericParityCheck& check) {
    LinearAlgebra::Matrix result(Structure::kScalarRows,
                                 kParityChunks * Structure::kAlpha);
    for (std::size_t row = 0; row < result.rows(); ++row) {
        for (std::size_t column = 0; column < result.columns(); ++column) {
            result(row, column) = check.coefficient_at(row, kDataColumns + column);
        }
    }
    return result;
}

}  // namespace

Encoder::Encoder(const std::string& artifact_path)
    : Encoder(CoefficientArtifact::load_fully_validated(artifact_path)) {}

Encoder::Encoder(const CoefficientArtifact::Artifact& validated_artifact)
    : parity_check_(validated_artifact.lambdas),
      parity_matrix_(extract_parity_matrix(parity_check_)),
      parity_inverse_(LinearAlgebra::invert(parity_matrix_)),
      inverse_build_count_(1U) {}

std::vector<Element> Encoder::data_rhs(const DataChunks& data) const {
    std::vector<Element> rhs(Structure::kScalarRows, GF16::kZero);
    for (std::size_t row = 0; row < Structure::kScalarRows; ++row) {
        for (std::size_t chunk = 0; chunk < Structure::kK; ++chunk) {
            for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
                const Element coefficient = parity_check_.coefficient_at(
                    row, Structure::global_column(chunk, subchunk));
                rhs[row] = GF16::add(
                    rhs[row], GF16::multiply(coefficient, data[chunk][subchunk]));
            }
        }
    }
    return rhs;
}

ParityChunks Encoder::encode(const DataChunks& data) const {
    const auto flattened = LinearAlgebra::multiply(parity_inverse_, data_rhs(data));
    ParityChunks parity{};
    for (std::size_t chunk = 0; chunk < kParityChunks; ++chunk) {
        std::copy_n(flattened.begin() + chunk * Structure::kAlpha,
                    Structure::kAlpha, parity[chunk].begin());
    }
    return parity;
}

ParityByteChunks Encoder::encode_bytes(const DataByteChunks& data) const {
    if (data.size() != Structure::kK) {
        throw std::invalid_argument("reference encoder requires the configured number of data byte chunks");
    }
    DataChunks elements{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        if (data[chunk].size() != kChunkBytes) {
            throw std::invalid_argument("reference encoder byte chunk has the wrong configured size");
        }
        const auto decoded = GF16::deserialize_big_endian(data[chunk]);
        std::copy(decoded.begin(), decoded.end(), elements[chunk].begin());
    }
    const auto parity = encode(elements);
    ParityByteChunks result;
    result.reserve(kParityChunks);
    for (const auto& chunk : parity) {
        result.push_back(GF16::serialize_big_endian(
            std::vector<Element>(chunk.begin(), chunk.end())));
    }
    return result;
}

Syndrome Encoder::syndrome(const DataChunks& data, const ParityChunks& parity) const {
    Syndrome result{};
    const auto rhs = data_rhs(data);
    const auto flattened_parity = [&] {
        std::vector<Element> value;
        value.reserve(kParityChunks * Structure::kAlpha);
        for (const auto& chunk : parity) {
            value.insert(value.end(), chunk.begin(), chunk.end());
        }
        return value;
    }();
    const auto parity_product = LinearAlgebra::multiply(parity_matrix_, flattened_parity);
    for (std::size_t row = 0; row < result.size(); ++row) {
        result[row] = GF16::add(rhs[row], parity_product[row]);
    }
    return result;
}

bool Encoder::verify_codeword(const DataChunks& data, const ParityChunks& parity) const {
    const auto value = syndrome(data, parity);
    return std::all_of(value.begin(), value.end(), [](Element element) {
        return element == GF16::kZero;
    });
}

}  // namespace ECProject::WiseCode::ReferenceCodec
