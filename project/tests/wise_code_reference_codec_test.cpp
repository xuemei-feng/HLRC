#include "wise_code/reference_codec.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace GF = W::GF16;
namespace LA = W::LinearAlgebra;
namespace R = W::ReferenceCodec;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Exception = std::exception, typename Action>
void require_throws(Action action, const std::string& message) {
    try {
        action();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void require_identity(const LA::Matrix& matrix, const std::string& message) {
    require(matrix.rows() == matrix.columns(), message + ": not square");
    for (std::size_t row = 0; row < matrix.rows(); ++row) {
        for (std::size_t column = 0; column < matrix.columns(); ++column) {
            require(matrix(row, column) == (row == column ? GF::kOne : GF::kZero),
                    message);
        }
    }
}

void test_linear_algebra() {
    const auto identity = LA::identity(5U);
    require_identity(LA::invert(identity), "identity inverse mismatch");

    LA::Matrix known(2U, 2U);
    known(0U, 0U) = 1U;
    known(0U, 1U) = 1U;
    known(1U, 0U) = 1U;
    known(1U, 1U) = 2U;
    const auto known_inverse = LA::invert(known);
    require_identity(LA::multiply(known, known_inverse), "known inverse mismatch");

    std::mt19937 random(0x5EEDU);
    LA::Matrix generated = LA::identity(12U);
    for (std::size_t operation = 0; operation < 100U; ++operation) {
        const std::size_t source = random() % generated.rows();
        std::size_t target = random() % generated.rows();
        if (target == source) {
            target = (target + 1U) % generated.rows();
        }
        const auto factor = static_cast<GF::Element>((random() % 0xFFFFU) + 1U);
        for (std::size_t column = 0; column < generated.columns(); ++column) {
            generated(target, column) = GF::add(
                generated(target, column), GF::multiply(factor, generated(source, column)));
        }
    }
    const auto generated_inverse = LA::invert(generated);
    require_identity(LA::multiply(generated, generated_inverse), "random A*inverse mismatch");
    require_identity(LA::multiply(generated_inverse, generated), "random inverse*A mismatch");

    LA::Matrix singular(2U, 2U, GF::kOne);
    require_throws<std::domain_error>([&] { static_cast<void>(LA::invert(singular)); },
                                      "singular matrix was accepted");
}

std::vector<GF::Element> flatten(const R::ParityChunks& parity) {
    std::vector<GF::Element> result;
    result.reserve(W::Structure::kScalarRows);
    for (const auto& chunk : parity) {
        result.insert(result.end(), chunk.begin(), chunk.end());
    }
    return result;
}

void require_zero_syndrome(const R::Syndrome& syndrome, const std::string& message) {
    require(std::all_of(syndrome.begin(), syndrome.end(), [](GF::Element value) {
        return value == GF::kZero;
    }), message);
}

void test_reference_encoder() {
    static_assert(W::Structure::kN == 100U && W::Structure::kK == 96U);
    static_assert(W::Structure::kM == 4U && W::Structure::kAlpha == 16U);
    require(W::Structure::global_column(96U, 0U) == 1536U, "first parity column mismatch");
    require(W::Structure::global_column(99U, 15U) == 1599U, "last parity column mismatch");

    static_assert(!std::is_constructible_v<R::Encoder, W::CoefficientArtifact::Artifact>,
                  "in-memory artifacts must not be a supported encoder entry point");
    const auto artifact = W::CoefficientArtifact::load(WISE_CODE_ARTIFACT_PATH);
    R::Encoder encoder(WISE_CODE_ARTIFACT_PATH);
    require(encoder.inverse_build_count_for_test() == 1U, "parity inverse cache count mismatch");
    require(encoder.parity_matrix().rows() == 64U &&
                encoder.parity_matrix().columns() == 64U,
            "H_P dimensions mismatch");
    require_identity(LA::multiply(encoder.parity_matrix(), encoder.parity_inverse()),
                     "official H_P is not invertible");

    R::DataChunks zero{};
    const auto zero_parity = encoder.encode(zero);
    require(std::all_of(zero_parity.begin(), zero_parity.end(), [](const R::Chunk& chunk) {
        return std::all_of(chunk.begin(), chunk.end(), [](GF::Element value) {
            return value == GF::kZero;
        });
    }), "zero input produced nonzero parity");
    require_zero_syndrome(encoder.syndrome(zero, zero_parity), "zero syndrome mismatch");

    R::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t symbol = 0; symbol < data[chunk].size(); ++symbol) {
            data[chunk][symbol] = static_cast<GF::Element>(
                (chunk * 257U + symbol * 4051U + 0x1234U) & 0xFFFFU);
        }
    }
    const auto original_data = data;
    const auto parity = encoder.encode(data);
    const auto parity_again = encoder.encode(data);
    require(data == original_data, "systematic data was modified");
    require(parity == parity_again, "reference encoding is not deterministic");
    require(encoder.verify_codeword(data, parity), "encoded codeword failed verification");
    require(encoder.inverse_build_count_for_test() == 1U, "encode rebuilt H_P inverse");

    std::vector<GF::Element> independent_rhs(W::Structure::kScalarRows, GF::kZero);
    const W::ParityCheck::NumericParityCheck independent_check(artifact.lambdas);
    for (const auto& slot : independent_check.scalar_expanded_slots()) {
        if (slot.global_column < W::Structure::kK * W::Structure::kAlpha) {
            const auto chunk = slot.global_column / W::Structure::kAlpha;
            const auto symbol = slot.global_column % W::Structure::kAlpha;
            independent_rhs[slot.scalar_row] = GF::add(
                independent_rhs[slot.scalar_row],
                GF::multiply(slot.value, data[chunk][symbol]));
        }
    }
    require(LA::multiply(encoder.parity_matrix(), flatten(parity)) == independent_rhs,
            "independent H_P*P == H_D*D cross-check failed");

    auto changed_data = data;
    changed_data[0U][0U] ^= 1U;
    require(!encoder.verify_codeword(changed_data, parity), "data corruption was undetected");
    auto changed_parity = parity;
    changed_parity[3U][15U] ^= 1U;
    require(!encoder.verify_codeword(data, changed_parity), "parity corruption was undetected");

    R::DataByteChunks bytes;
    bytes.reserve(data.size());
    for (const auto& chunk : data) {
        bytes.push_back(GF::serialize_big_endian(
            std::vector<GF::Element>(chunk.begin(), chunk.end())));
    }
    require(bytes.front()[0] == static_cast<std::uint8_t>(data[0U][0U] >> 8U) &&
                bytes.front()[1] == static_cast<std::uint8_t>(data[0U][0U] & 0xFFU),
            "known big-endian mapping mismatch");
    const auto parity_bytes = encoder.encode_bytes(bytes);
    require(parity_bytes.size() == 4U, "byte parity chunk count mismatch");
    for (std::size_t chunk = 0; chunk < parity_bytes.size(); ++chunk) {
        require(parity_bytes[chunk].size() == 32U, "byte parity chunk width mismatch");
        const auto decoded = GF::deserialize_big_endian(parity_bytes[chunk]);
        require(std::equal(decoded.begin(), decoded.end(), parity[chunk].begin()),
                "byte and element APIs disagree");
    }
    auto wrong_count = bytes;
    wrong_count.pop_back();
    require_throws<std::invalid_argument>([&] { encoder.encode_bytes(wrong_count); },
                                          "wrong byte chunk count was accepted");
    auto wrong_size = bytes;
    wrong_size[0U].pop_back();
    require_throws<std::invalid_argument>([&] { encoder.encode_bytes(wrong_size); },
                                          "odd byte chunk was accepted");
    wrong_size = bytes;
    wrong_size[0U].push_back(0U);
    wrong_size[0U].push_back(0U);
    require_throws<std::invalid_argument>([&] { encoder.encode_bytes(wrong_size); },
                                          "oversized byte chunk was accepted");

}


void test_bulk_encoder() {
    R::Encoder encoder(WISE_CODE_ARTIFACT_PATH);
    for (const std::size_t symbols : {1U, 33U}) {
        for (const std::size_t workers : {1U, 3U}) {
            const std::size_t subchunk_bytes = symbols * GF::kSerializedElementSize;
            std::vector<std::vector<std::uint8_t>> streams(
                W::Structure::kK, std::vector<std::uint8_t>(W::Structure::kAlpha * subchunk_bytes));
            std::vector<R::DataChunks> lanes(symbols);
            for (std::size_t lane = 0; lane < symbols; ++lane) {
                for (std::size_t chunk = 0; chunk < W::Structure::kK; ++chunk) {
                    for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                        const auto value = static_cast<GF::Element>(
                            (lane * 1049U + chunk * 257U + subchunk * 4051U + 0x1234U) & 0xffffU);
                        lanes[lane][chunk][subchunk] = value;
                        const auto offset = subchunk * subchunk_bytes + lane * 2U;
                        streams[chunk][offset] = static_cast<std::uint8_t>(value >> 8U);
                        streams[chunk][offset + 1U] = static_cast<std::uint8_t>(value);
                    }
                }
            }
            const auto bulk = encoder.encode_bulk_bytes_with_reader(symbols,
                [&](std::size_t chunk, std::size_t subchunk) {
                    return R::BulkByteView{streams[chunk].data() + subchunk * subchunk_bytes,
                                           subchunk_bytes};
                }, workers);
            for (std::size_t lane = 0; lane < symbols; ++lane) {
                const auto scalar = encoder.encode(lanes[lane]);
                for (std::size_t chunk = 0; chunk < scalar.size(); ++chunk) {
                    for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                        const auto offset = subchunk * subchunk_bytes + lane * 2U;
                        const auto value = static_cast<GF::Element>(
                            (static_cast<GF::Element>(bulk[chunk][offset]) << 8U) |
                            bulk[chunk][offset + 1U]);
                        require(value == scalar[chunk][subchunk],
                                "bulk and scalar encoders disagree");
                    }
                }
            }
        }
    }
}

}  // namespace

int main() {
    try {
        test_linear_algebra();
        test_reference_encoder();
        test_bulk_encoder();
        std::cout << "WiseCode Step 5 reference encoder tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode Step 5 test failure: " << error.what() << '\n';
        return 1;
    }
}
