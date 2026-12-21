#include "wise_code/reference_codec.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define WISE_CODE_CODEC_HAS_AVX2_TARGET 1
#else
#define WISE_CODE_CODEC_HAS_AVX2_TARGET 0
#endif

namespace ECProject::WiseCode::ReferenceCodec {
namespace {

constexpr std::size_t kParityChunks = Structure::kN - Structure::kK;
constexpr std::size_t kDataColumns = Structure::kK * Structure::kAlpha;
constexpr std::size_t kChunkBytes = Structure::kAlpha * GF16::kSerializedElementSize;

#if WISE_CODE_CODEC_HAS_AVX2_TARGET
__attribute__((target("avx2")))
void accumulate_big_endian_avx2(const std::uint8_t* source, std::uint8_t* destination,
                                std::size_t bytes, GF16::Element coefficient) noexcept {
    const __m256i swap = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i reduction = _mm256_set1_epi16(0x100B);
    for (std::size_t offset = 0; offset < bytes; offset += 32U) {
        __m256i value = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset)), swap);
        __m256i product = zero;
        unsigned bits = coefficient;
        while (bits != 0U) {
            if ((bits & 1U) != 0U) product = _mm256_xor_si256(product, value);
            bits >>= 1U;
            if (bits == 0U) break;
            const __m256i carry = _mm256_cmpgt_epi16(zero, value);
            value = _mm256_xor_si256(_mm256_slli_epi16(value, 1),
                                     _mm256_and_si256(carry, reduction));
        }
        const __m256i current = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                            _mm256_xor_si256(current, product));
    }
}

__attribute__((target("avx2")))
void native_to_big_endian_avx2(std::uint8_t* data, std::size_t bytes) noexcept {
    const __m256i swap = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    for (std::size_t offset = 0; offset < bytes; offset += 32U) {
        const __m256i value = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(data + offset));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(data + offset),
                            _mm256_shuffle_epi8(value, swap));
    }
}
#endif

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
      inverse_build_count_(1U) {
    for (std::size_t output = 0; output < Structure::kScalarRows; ++output) {
        auto& coefficients = bulk_coefficients_[output];
        for (std::size_t input = 0; input < kDataColumns; ++input) {
            Element coefficient = GF16::kZero;
            for (std::size_t row = 0; row < Structure::kScalarRows; ++row) {
                coefficient = GF16::add(coefficient, GF16::multiply(
                    parity_inverse_(output, row), parity_check_.coefficient_at(row, input)));
            }
            if (coefficient != GF16::kZero) coefficients.push_back({input, coefficient});
        }
    }
}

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


ParityByteChunks Encoder::encode_bulk_bytes_with_reader(
    std::size_t symbols_per_subchunk, const BulkDataReader& reader,
    std::size_t workers) const {
    if (!reader) throw std::invalid_argument("bulk data reader must not be empty");
    if (symbols_per_subchunk == 0U) {
        throw std::invalid_argument("symbols per subchunk must be greater than zero");
    }
    if (workers == 0U) throw std::invalid_argument("bulk encoder workers must be greater than zero");
    constexpr auto maximum = std::numeric_limits<std::size_t>::max();
    if (symbols_per_subchunk > maximum / GF16::kSerializedElementSize) {
        throw std::invalid_argument("bulk subchunk byte size overflows size_t");
    }
    const std::size_t bytes = symbols_per_subchunk * GF16::kSerializedElementSize;
    if (bytes > maximum / Structure::kAlpha) {
        throw std::invalid_argument("bulk parity chunk size overflows size_t");
    }
    std::array<BulkByteView, kDataColumns> inputs{};
    for (std::size_t chunk = 0; chunk < Structure::kK; ++chunk) {
        for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
            auto& input = inputs[Structure::global_column(chunk, subchunk)];
            input = reader(chunk, subchunk);
            if (input.data == nullptr || input.size != bytes) {
                throw std::invalid_argument("bulk data reader returned an invalid byte view");
            }
        }
    }
    ParityByteChunks result(kParityChunks, ByteChunk(Structure::kAlpha * bytes, 0U));
    const auto compute_output = [&](std::size_t output) {
        auto* destination = result[output / Structure::kAlpha].data() +
                            (output % Structure::kAlpha) * bytes;
#if WISE_CODE_CODEC_HAS_AVX2_TARGET
        __builtin_cpu_init();
        if (__builtin_cpu_supports("avx2") && bytes % 32U == 0U) {
            for (const auto& [input, coefficient] : bulk_coefficients_[output]) {
                accumulate_big_endian_avx2(inputs[input].data, destination, bytes, coefficient);
            }
            native_to_big_endian_avx2(destination, bytes);
            return;
        }
#endif
        for (const auto& [input, coefficient] : bulk_coefficients_[output]) {
            const auto* source = inputs[input].data;
            for (std::size_t offset = 0; offset < bytes; offset += 2U) {
                Element current = static_cast<Element>((destination[offset] << 8U) |
                                                       destination[offset + 1U]);
                const Element value = static_cast<Element>((source[offset] << 8U) |
                                                           source[offset + 1U]);
                current = GF16::add(current, GF16::multiply(coefficient, value));
                destination[offset] = static_cast<std::uint8_t>(current >> 8U);
                destination[offset + 1U] = static_cast<std::uint8_t>(current);
            }
        }
    };
    const std::size_t worker_count = std::min(workers, Structure::kScalarRows);
    std::atomic<std::size_t> next{0U};
    std::vector<std::thread> threads;
    threads.reserve(worker_count);
    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        threads.emplace_back([&] {
            for (;;) {
                const auto output = next.fetch_add(1U);
                if (output >= Structure::kScalarRows) return;
                compute_output(output);
            }
        });
    }
    for (auto& thread : threads) thread.join();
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
