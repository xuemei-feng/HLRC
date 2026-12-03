#include "wise_code/reference_decoder.h"

#include <algorithm>
#include <stdexcept>

namespace ECProject::WiseCode::ReferenceDecoder {
namespace {
constexpr std::size_t kChunkBytes = Structure::kAlpha * GF16::kSerializedElementSize;
void validate(const PartialCodeword& partial, const std::vector<std::size_t>& lost) {
    if (lost.empty() || lost.size() > Structure::kM) {
        throw std::invalid_argument("reference decoder requires 1..4 lost chunks");
    }
    std::array<bool, Structure::kN> erased{};
    for (const auto chunk : lost) {
        if (chunk >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
        if (erased[chunk]) throw std::invalid_argument("lost chunk indices must be unique");
        erased[chunk] = true;
    }
    for (std::size_t chunk = 0; chunk < Structure::kN; ++chunk) {
        if (partial[chunk].has_value() == erased[chunk]) {
            throw std::invalid_argument("partial codeword presence does not match lost chunks");
        }
    }
}
}  // namespace

Decoder::Decoder(const std::string& artifact_path)
    : parity_check_(CoefficientArtifact::load_fully_validated(artifact_path).lambdas) {}

RecoveredChunks Decoder::decode(const PartialCodeword& partial,
                                const std::vector<std::size_t>& lost) const {
    validate(partial, lost);
    const std::size_t unknowns = lost.size() * Structure::kAlpha;
    LinearAlgebra::Matrix matrix(Structure::kScalarRows, unknowns);
    std::vector<GF16::Element> rhs(Structure::kScalarRows, GF16::kZero);
    for (std::size_t row = 0; row < Structure::kScalarRows; ++row) {
        for (std::size_t j = 0; j < lost.size(); ++j) {
            for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
                matrix(row, j * Structure::kAlpha + subchunk) = parity_check_.coefficient_at(
                    row, Structure::global_column(lost[j], subchunk));
            }
        }
        for (std::size_t chunk = 0; chunk < Structure::kN; ++chunk) {
            if (!partial[chunk]) continue;
            for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
                rhs[row] = GF16::add(rhs[row], GF16::multiply(
                    parity_check_.coefficient_at(row, Structure::global_column(chunk, subchunk)),
                    (*partial[chunk])[subchunk]));
            }
        }
    }
    const auto solution = LinearAlgebra::solve_unique(matrix, rhs);
    RecoveredChunks recovered(lost.size());
    for (std::size_t j = 0; j < lost.size(); ++j) {
        std::copy_n(solution.begin() + j * Structure::kAlpha,
                    Structure::kAlpha, recovered[j].begin());
    }
    return recovered;
}

std::vector<std::vector<std::uint8_t>> Decoder::decode_bytes(
    const PartialByteCodeword& partial, const std::vector<std::size_t>& lost) const {
    PartialCodeword elements{};
    for (std::size_t chunk = 0; chunk < Structure::kN; ++chunk) {
        if (!partial[chunk]) continue;
        if (partial[chunk]->size() != kChunkBytes) {
            throw std::invalid_argument("each decoder byte chunk must be exactly 32 bytes");
        }
        const auto decoded = GF16::deserialize_big_endian(*partial[chunk]);
        ReferenceCodec::Chunk value{};
        std::copy(decoded.begin(), decoded.end(), value.begin());
        elements[chunk] = value;
    }
    const auto recovered = decode(elements, lost);
    std::vector<std::vector<std::uint8_t>> result;
    result.reserve(recovered.size());
    for (const auto& value : recovered) {
        result.push_back(GF16::serialize_big_endian(
            std::vector<GF16::Element>(value.begin(), value.end())));
    }
    return result;
}

}  // namespace ECProject::WiseCode::ReferenceDecoder
