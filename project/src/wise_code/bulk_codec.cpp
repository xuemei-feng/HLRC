#include "wise_code/bulk_codec.h"
#include "wise_code/coefficient_artifact.h"
#include "wise_code/parity_check.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <stdexcept>
#include <thread>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#include <immintrin.h>
#define WISE_CODE_BULK_HAS_AVX2 1
#else
#define WISE_CODE_BULK_HAS_AVX2 0
#endif

namespace ECProject::WiseCode::BulkCodec {
namespace {

constexpr std::size_t kDataColumns = Structure::kK * Structure::kAlpha;
constexpr std::size_t kRows = Structure::kScalarRows;
constexpr std::size_t kTileBytes = 64U * 1024U;

LinearAlgebra::Matrix extract_data_matrix(const std::string& artifact_path) {
    const auto artifact = CoefficientArtifact::load_fully_validated(artifact_path);
    const ParityCheck::NumericParityCheck check(artifact.lambdas);
    LinearAlgebra::Matrix result(kRows, kDataColumns);
    for (std::size_t row = 0; row < kRows; ++row) {
        for (std::size_t column = 0; column < kDataColumns; ++column) {
            result(row, column) = check.coefficient_at(row, column);
        }
    }
    return result;
}

#if WISE_CODE_BULK_HAS_AVX2
__attribute__((target("avx2")))
void multiply_add_avx2(const std::uint8_t* source, std::uint8_t* destination,
                       std::size_t bytes, GF16::Element coefficient) noexcept {
    const __m256i swap = _mm256_setr_epi8(
        1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,
        1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i reduction = _mm256_set1_epi16(0x100B);
    std::size_t offset = 0U;
    for (; offset + 32U <= bytes; offset += 32U) {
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
    for (; offset < bytes; offset += 2U) {
        const auto input = static_cast<GF16::Element>(
            (static_cast<GF16::Element>(source[offset]) << 8U) | source[offset + 1U]);
        GF16::Element current;
        std::memcpy(&current, destination + offset, sizeof(current));
        current ^= GF16::multiply(coefficient, input);
        std::memcpy(destination + offset, &current, sizeof(current));
    }
}

__attribute__((target("avx2")))
void native_to_big_endian(std::uint8_t* destination, std::size_t bytes) noexcept {
    const __m256i swap = _mm256_setr_epi8(
        1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14,
        1,0,3,2,5,4,7,6,9,8,11,10,13,12,15,14);
    std::size_t offset = 0U;
    for (; offset + 32U <= bytes; offset += 32U) {
        const __m256i value = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                            _mm256_shuffle_epi8(value, swap));
    }
    for (; offset < bytes; offset += 2U) std::swap(destination[offset], destination[offset + 1U]);
}
#endif

void multiply_add(const std::uint8_t* source, std::uint8_t* destination,
                  std::size_t bytes, GF16::Element coefficient) {
#if WISE_CODE_BULK_HAS_AVX2
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2")) {
        multiply_add_avx2(source, destination, bytes, coefficient);
        return;
    }
#endif
    for (std::size_t offset = 0; offset < bytes; offset += 2U) {
        const auto input = static_cast<GF16::Element>(
            (static_cast<GF16::Element>(source[offset]) << 8U) | source[offset + 1U]);
        GF16::Element current;
        std::memcpy(&current, destination + offset, sizeof(current));
        current ^= GF16::multiply(coefficient, input);
        std::memcpy(destination + offset, &current, sizeof(current));
    }
}

void finish_output(std::uint8_t* destination, std::size_t bytes) {
#if WISE_CODE_BULK_HAS_AVX2
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx2")) {
        native_to_big_endian(destination, bytes);
        return;
    }
#endif
    for (std::size_t offset = 0; offset < bytes; offset += 2U) {
        std::swap(destination[offset], destination[offset + 1U]);
    }
}

template <typename Function>
void parallel_outputs(std::size_t outputs, std::size_t workers, Function function) {
    const std::size_t count = std::min(workers, outputs);
    if (count <= 1U) {
        for (std::size_t output = 0; output < outputs; ++output) function(output);
        return;
    }
    std::atomic<std::size_t> next{0U};
    std::vector<std::thread> threads;
    threads.reserve(count);
    for (std::size_t worker = 0; worker < count; ++worker) {
        threads.emplace_back([&] {
            for (;;) {
                const auto output = next.fetch_add(1U);
                if (output >= outputs) return;
                function(output);
            }
        });
    }
    for (auto& thread : threads) thread.join();
}

}  // namespace

Encoder::Encoder(const std::string& artifact_path)
    : reference_(artifact_path), data_matrix_(extract_data_matrix(artifact_path)) {}

void Encoder::encode(const DataViews& data, const ParityViews& parity,
                     std::size_t workers, Workspace* workspace) const {
    if (workers == 0U) throw std::invalid_argument("bulk encoding workers must be positive");
    const std::size_t chunk_bytes = data.front().size;
    if (chunk_bytes == 0U || chunk_bytes % (Structure::kAlpha * GF16::kSerializedElementSize) != 0U) {
        throw std::invalid_argument("bulk chunk size must be positive and divisible by 32");
    }
    for (const auto& view : data) {
        if (view.data == nullptr || view.size != chunk_bytes) throw std::invalid_argument("invalid bulk data view");
    }
    for (const auto& view : parity) {
        if (view.data == nullptr || view.size != chunk_bytes) throw std::invalid_argument("invalid bulk parity view");
    }
    const std::size_t subchunk_bytes = chunk_bytes / Structure::kAlpha;
    Workspace local_workspace;
    Workspace& active = workspace == nullptr ? local_workspace : *workspace;
    active.rhs.resize(kRows * subchunk_bytes);
    auto& rhs = active.rhs;
    const auto first_stage = [&](std::size_t output) {
        auto* destination = rhs.data() + output * subchunk_bytes;
        std::memset(destination, 0, subchunk_bytes);
        for (std::size_t tile = 0; tile < subchunk_bytes; tile += kTileBytes) {
            const auto bytes = std::min(kTileBytes, subchunk_bytes - tile);
            for (std::size_t input = 0; input < kDataColumns; ++input) {
                const auto coefficient = data_matrix_(output, input);
                if (coefficient == GF16::kZero) continue;
                const auto* source = data[input / Structure::kAlpha].data +
                                     (input % Structure::kAlpha) * subchunk_bytes + tile;
                multiply_add(source, destination + tile, bytes, coefficient);
            }
            finish_output(destination + tile, bytes);
        }
    };
    parallel_outputs(kRows, workers, first_stage);

    const auto second_stage = [&](std::size_t output) {
        auto* destination = parity[output / Structure::kAlpha].data +
                            (output % Structure::kAlpha) * subchunk_bytes;
        std::memset(destination, 0, subchunk_bytes);
        for (std::size_t tile = 0; tile < subchunk_bytes; tile += kTileBytes) {
            const auto bytes = std::min(kTileBytes, subchunk_bytes - tile);
            for (std::size_t input = 0; input < kRows; ++input) {
                const auto coefficient = reference_.parity_inverse()(output, input);
                if (coefficient == GF16::kZero) continue;
                multiply_add(rhs.data() + input * subchunk_bytes + tile,
                             destination + tile, bytes, coefficient);
            }
            finish_output(destination + tile, bytes);
        }
    };
    parallel_outputs(kRows, workers, second_stage);
}

}  // namespace ECProject::WiseCode::BulkCodec
