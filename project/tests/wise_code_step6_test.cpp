#include "wise_code/reference_decoder.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace GF = W::GF16;
namespace LA = W::LinearAlgebra;
namespace R = W::ReferenceCodec;
namespace D = W::ReferenceDecoder;
namespace S = W::SingleRepair;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}
template <typename E = std::exception, typename F>
void require_throws(F action, const std::string& message) {
    try { action(); } catch (const E&) { return; }
    throw std::runtime_error(message);
}

void test_artifact_gate() {
    auto artifact = W::CoefficientArtifact::load(WISE_CODE_ARTIFACT_PATH);
    W::CoefficientArtifact::require_fully_validated(artifact);
    artifact.validation.complete = false;
    require_throws<std::invalid_argument>(
        [&] { W::CoefficientArtifact::require_fully_validated(artifact); },
        "incomplete artifact passed the shared gate");
}

void test_solve_unique() {
    for (const std::size_t columns : {16U, 32U, 48U, 64U}) {
        LA::Matrix matrix(64U, columns);
        for (std::size_t column = 0; column < columns; ++column) {
            matrix(column, column) = GF::kOne;
        }
        std::vector<GF::Element> expected(columns);
        for (std::size_t i = 0; i < columns; ++i) expected[i] = static_cast<GF::Element>(i + 7U);
        require(LA::solve_unique(matrix, LA::multiply(matrix, expected)) == expected,
                "rectangular unique solve mismatch");
    }
    LA::Matrix delayed(64U, 16U);
    for (std::size_t row = 1; row < 16U; ++row) delayed(row, row - 1U) = GF::kOne;
    delayed(16U, 15U) = GF::kOne;
    std::vector<GF::Element> expected(16U, 9U);
    require(LA::solve_unique(delayed, LA::multiply(delayed, expected)) == expected,
            "solver incorrectly relied on first N rows");
    LA::Matrix deficient(64U, 16U);
    for (std::size_t i = 0; i < 15U; ++i) deficient(i, i) = GF::kOne;
    require_throws<std::domain_error>([&] { LA::solve_unique(deficient, std::vector<GF::Element>(64U)); },
                                      "rank deficiency accepted");
    LA::Matrix redundant(17U, 16U);
    for (std::size_t i = 0; i < 16U; ++i) redundant(i, i) = GF::kOne;
    auto rhs = std::vector<GF::Element>(17U); rhs.back() = GF::kOne;
    require_throws<std::domain_error>([&] { LA::solve_unique(redundant, rhs); },
                                      "inconsistent redundancy accepted");
    require_throws<std::invalid_argument>([&] { LA::solve_unique(redundant, {}); }, "bad rhs accepted");
    require_throws<std::invalid_argument>([&] { LA::solve_unique(LA::Matrix(2U, 3U), {0U, 0U}); },
                                            "underdetermined matrix accepted");
}

R::CodewordChunks make_codeword(R::Encoder& encoder, std::size_t lane = 0U) {
    R::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk) {
            data[chunk][subchunk] = static_cast<GF::Element>(
                (lane * 104729U + chunk * 811U + subchunk * 4051U +
                 lane * chunk * 37U + lane * subchunk * 101U + 0x2345U) & 0xFFFFU);
        }
    }
    const auto parity = encoder.encode(data);
    R::CodewordChunks result{};
    std::copy(data.begin(), data.end(), result.begin());
    std::copy(parity.begin(), parity.end(), result.begin() + W::Structure::kK);
    return result;
}

D::PartialCodeword partial_of(const R::CodewordChunks& codeword,
                              const std::vector<std::size_t>& lost) {
    D::PartialCodeword result{};
    for (std::size_t i = 0; i < result.size(); ++i) result[i] = codeword[i];
    for (const auto i : lost) result[i].reset();
    return result;
}
D::PartialByteCodeword byte_partial_of(const D::PartialCodeword& partial) {
    D::PartialByteCodeword result{};
    for (std::size_t i = 0; i < result.size(); ++i) if (partial[i]) {
        result[i] = GF::serialize_big_endian(
            std::vector<GF::Element>(partial[i]->begin(), partial[i]->end()));
    }
    return result;
}
void require_syndrome_zero(R::Encoder& encoder, const R::CodewordChunks& codeword) {
    R::DataChunks data{}; R::ParityChunks parity{};
    std::copy_n(codeword.begin(), data.size(), data.begin());
    std::copy_n(codeword.begin() + W::Structure::kK, parity.size(), parity.begin());
    require(encoder.verify_codeword(data, parity), "recovered codeword has nonzero syndrome");
}

void test_decoder(R::Encoder& encoder, const R::CodewordChunks& codeword) {
    D::Decoder decoder(WISE_CODE_ARTIFACT_PATH);
    const std::vector<std::vector<std::size_t>> cases{
        {0U}, {96U}, {1U, 9U}, {2U, 97U}, {3U, 40U, 98U},
        {96U, 97U, 98U, 99U}, {0U, 8U, 16U, 24U}, {0U, 4U, 8U, 12U}};
    for (const auto& lost : cases) {
        auto partial = partial_of(codeword, lost);
        const auto recovered = decoder.decode(partial, lost);
        require(recovered.size() == lost.size(), "decoder result count mismatch");
        auto filled = codeword;
        for (std::size_t j = 0; j < lost.size(); ++j) {
            require(recovered[j] == codeword[lost[j]], "decoder value/order mismatch");
            filled[lost[j]] = recovered[j];
        }
        require_syndrome_zero(encoder, filled);
    }
    const std::vector<std::size_t> unordered{98U, 7U, 96U};
    auto partial = partial_of(codeword, unordered);
    const auto recovered = decoder.decode(partial, unordered);
    for (std::size_t j = 0; j < unordered.size(); ++j) require(recovered[j] == codeword[unordered[j]],
                                                                  "unordered lost order changed");
    const auto bytes = byte_partial_of(partial);
    const auto byte_recovered = decoder.decode_bytes(bytes, unordered);
    for (std::size_t j = 0; j < unordered.size(); ++j) {
        require(byte_recovered[j] == GF::serialize_big_endian(std::vector<GF::Element>(
                    recovered[j].begin(), recovered[j].end())), "decoder byte API mismatch");
    }
    auto corrupted = partial_of(codeword, {0U}); corrupted[1U]->at(0U) ^= 1U;
    require_throws<std::domain_error>([&] { decoder.decode(corrupted, {0U}); },
                                      "inconsistent healthy data accepted");
    auto valid = partial_of(codeword, {0U});
    require_throws<std::invalid_argument>([&] { decoder.decode(valid, {}); }, "empty loss accepted");
    require_throws<std::invalid_argument>([&] { decoder.decode(valid, {0U,1U,2U,3U,4U}); }, "five losses accepted");
    require_throws<std::invalid_argument>([&] { decoder.decode(valid, {0U,0U}); }, "duplicate loss accepted");
    require_throws<std::invalid_argument>([&] { decoder.decode(valid, {100U}); }, "OOR loss accepted");
    auto mismatch = valid; mismatch[1U].reset();
    require_throws<std::invalid_argument>([&] { decoder.decode(mismatch, {0U}); }, "presence mismatch accepted");
    auto wrong_bytes = byte_partial_of(valid); wrong_bytes[1U]->pop_back();
    require_throws<std::invalid_argument>([&] { decoder.decode_bytes(wrong_bytes, {0U}); }, "31 bytes accepted");
    wrong_bytes = byte_partial_of(valid); wrong_bytes[1U]->push_back(0U);
    require_throws<std::invalid_argument>([&] { decoder.decode_bytes(wrong_bytes, {0U}); }, "33 bytes accepted");
}

void verify_plan(const S::RepairPlan& plan) {
    require(plan.helpers.size() == 99U, "repair helper count mismatch");
    std::size_t total = 0U;
    std::size_t siblings = 0U;
    for (const auto& helper : plan.helpers) {
        require(std::is_sorted(helper.subchunks.begin(), helper.subchunks.end()), "helper reads unsorted");
        require(std::adjacent_find(helper.subchunks.begin(), helper.subchunks.end()) == helper.subchunks.end(),
                "helper reads duplicated");
        const bool sibling = helper.chunk % 8U == plan.lost_chunk % 8U;
        siblings += sibling ? 1U : 0U;
        const auto expected = sibling ? 16U : 4U;
        require(helper.subchunks.size() == expected, "sibling/non-sibling read count mismatch");
        total += expected;
    }
    const auto expected_siblings = plan.lost_chunk % 8U < 4U ? 12U : 11U;
    require(siblings == expected_siblings, "healthy sibling count mismatch");
    const auto expected_total = plan.lost_chunk % 8U < 4U ? 540U : 528U;
    require(total == expected_total && plan.total_elements == expected_total, "element traffic mismatch");
    require(plan.total_bytes == expected_total * 2U, "byte traffic mismatch");
    require(std::abs(plan.normalized_chunk_traffic - static_cast<double>(expected_total) / 16.0) < 1e-12,
            "normalized traffic mismatch");
    for (const auto row : plan.selected_block_rows) {
        require(W::Structure::digit(row, plan.s) == plan.x, "selected row mismatch");
    }
}

void test_single_repair(R::Encoder& encoder, const R::CodewordChunks& codeword) {
    S::Repairer repairer(WISE_CODE_ARTIFACT_PATH);
    for (std::size_t lost = 0; lost < W::Structure::kN; ++lost) verify_plan(repairer.plan(lost));
    for (const auto lost : {0U, 4U, 95U, 96U, 99U}) {
        auto partial = partial_of(codeword, {lost});
        const auto result = repairer.repair(partial, lost);
        require(result.recovered == codeword[lost], "single repair mismatch");
        const auto plan = repairer.plan(lost);
        std::set<std::pair<std::size_t, std::size_t>> expected_reads;
        for (const auto& helper : plan.helpers) {
            for (const auto subchunk : helper.subchunks) {
                expected_reads.emplace(helper.chunk, subchunk);
            }
        }
        std::set<std::pair<std::size_t, std::size_t>> actual_reads;
        std::size_t reader_calls = 0U;
        const auto reader_result = repairer.repair_with_reader(
            lost, [&](std::size_t chunk, std::size_t subchunk) {
                ++reader_calls;
                require(chunk != lost, "reader requested the lost chunk");
                require(expected_reads.count({chunk, subchunk}) == 1U,
                        "reader requested an unplanned element");
                require(actual_reads.emplace(chunk, subchunk).second,
                        "reader requested an element more than once");
                return codeword[chunk][subchunk];
            });
        require(reader_result.recovered == codeword[lost], "reader repair mismatch");
        require(reader_result.plan.total_elements == plan.total_elements,
                "reader repair returned a different plan");
        require(reader_calls == plan.total_elements && actual_reads == expected_reads,
                "reader calls do not exactly match the repair plan");
        actual_reads.clear();
        reader_calls = 0U;
        const auto recovered_only = repairer.recover_with_reader(
            lost, [&](std::size_t chunk, std::size_t subchunk) {
                ++reader_calls;
                require(chunk != lost, "recovery reader requested the lost chunk");
                require(expected_reads.count({chunk, subchunk}) == 1U,
                        "recovery reader requested an unplanned element");
                require(actual_reads.emplace(chunk, subchunk).second,
                        "recovery reader requested an element more than once");
                return codeword[chunk][subchunk];
            });
        require(recovered_only == codeword[lost], "chunk-only reader recovery mismatch");
        require(reader_calls == plan.total_elements && actual_reads == expected_reads,
                "chunk-only reader calls do not exactly match the repair plan");
        auto filled = codeword; filled[lost] = result.recovered; require_syndrome_zero(encoder, filled);
        const auto bytes = repairer.repair_bytes(byte_partial_of(partial), lost);
        require(bytes.recovered == GF::serialize_big_endian(std::vector<GF::Element>(
                    result.recovered.begin(), result.recovered.end())), "repair byte API mismatch");
        auto poisoned = partial;
        for (const auto& helper : result.plan.helpers) {
            std::set<std::size_t> planned(helper.subchunks.begin(), helper.subchunks.end());
            for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                if (!planned.count(subchunk)) (*poisoned[helper.chunk])[subchunk] ^= static_cast<GF::Element>(0xA5A5U + subchunk);
            }
        }
        require(repairer.repair(poisoned, lost).recovered == result.recovered,
                "repair read an unplanned subchunk");
    }
    constexpr std::size_t lanes = 7U;
    std::array<R::CodewordChunks, lanes> bulk_codewords{};
    for (std::size_t lane = 0; lane < lanes; ++lane) {
        bulk_codewords[lane] = make_codeword(encoder, lane + 1U);
    }
    std::array<std::array<std::vector<std::uint8_t>, W::Structure::kAlpha>,
               W::Structure::kN> bytes{};
    for (std::size_t chunk = 0; chunk < W::Structure::kN; ++chunk) {
        for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
            std::vector<GF::Element> values;
            values.reserve(lanes);
            for (std::size_t lane = 0; lane < lanes; ++lane) {
                values.push_back(bulk_codewords[lane][chunk][subchunk]);
            }
            bytes[chunk][subchunk] = GF::serialize_big_endian(values);
        }
    }
    for (const auto lost : {0U, 4U, 95U, 99U}) {
        const auto estimate = repairer.bulk_work_estimate(lost);
        const auto plan = repairer.plan(lost);
        require(estimate.planned_inputs == plan.total_elements,
                "bulk estimate input count mismatch");
        require(estimate.nonzero_recovery_coefficients > 0U,
                "bulk estimate has no nonzero coefficients");
        require(estimate.nonzero_recovery_coefficients <=
                    estimate.planned_inputs * W::Structure::kAlpha,
                "bulk estimate coefficient count exceeds dense bound");
        require(estimate.gf_multiply_adds_per_symbol_lane ==
                    estimate.nonzero_recovery_coefficients,
                "bulk estimate multiply-add count mismatch");
        const auto bulk = repairer.recover_bulk_bytes_with_reader(
            lost, lanes, [&](std::size_t chunk, std::size_t subchunk) {
                const auto& value = bytes[chunk][subchunk];
                return S::BulkByteView{value.data(), value.size()};
            });
        require(bulk.size() == lanes * W::Structure::kAlpha * 2U,
                "bulk result size mismatch");
        for (std::size_t lane = 0; lane < lanes; ++lane) {
            const auto scalar = repairer.recover_with_reader(
                lost, [&](std::size_t chunk, std::size_t subchunk) {
                    return bulk_codewords[lane][chunk][subchunk];
                });
            for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                const std::size_t offset = subchunk * lanes * 2U + lane * 2U;
                const auto value = static_cast<GF::Element>(
                    (static_cast<GF::Element>(bulk[offset]) << 8U) | bulk[offset + 1U]);
                require(value == scalar[subchunk], "bulk/scalar recovery mismatch");
                require(value == bulk_codewords[lane][lost][subchunk],
                        "bulk recovery differs from independently encoded codeword");
            }
        }
    }
    for (const std::size_t symbols : {32U, 33U, 64U, 65U}) {
        std::vector<R::CodewordChunks> random_codewords;
        random_codewords.reserve(symbols);
        for (std::size_t lane = 0; lane < symbols; ++lane) {
            random_codewords.push_back(make_codeword(encoder, lane + 101U));
        }
        std::array<std::array<std::vector<std::uint8_t>, W::Structure::kAlpha>,
                   W::Structure::kN> random_bytes{};
        for (std::size_t chunk = 0; chunk < W::Structure::kN; ++chunk) {
            for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                std::vector<GF::Element> values;
                values.reserve(symbols);
                for (const auto& value : random_codewords) {
                    values.push_back(value[chunk][subchunk]);
                }
                random_bytes[chunk][subchunk] = GF::serialize_big_endian(values);
            }
        }
        for (std::size_t lost = 0; lost < W::Structure::kN; ++lost) {
            const auto reader = [&](std::size_t chunk, std::size_t subchunk) {
                const auto& value = random_bytes[chunk][subchunk];
                return S::BulkByteView{value.data(), value.size()};
            };
            const auto scalar = repairer.recover_bulk_bytes_scalar_with_reader(
                lost, symbols, reader);
            for (const std::size_t workers : {1U, 4U, 16U}) {
                const auto optimized = repairer.recover_bulk_bytes_with_reader(
                    lost, symbols, reader,
                    {S::BulkRecoveryKernel::Optimized, workers});
                require(optimized == scalar,
                        "optimized bulk recovery differs from scalar reference");
                const auto simd_shift = repairer.recover_bulk_bytes_with_reader(
                    lost, symbols, reader,
                    {S::BulkRecoveryKernel::SimdShift, workers});
                require(simd_shift == scalar,
                        "shift SIMD bulk recovery differs from scalar reference");
                const auto simd = repairer.recover_bulk_bytes_with_reader(
                    lost, symbols, reader,
                    {S::BulkRecoveryKernel::Simd, workers});
                require(simd == scalar,
                        "table SIMD bulk recovery differs from scalar reference");
            }
            for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                for (std::size_t lane = 0; lane < symbols; ++lane) {
                    const std::size_t offset = (subchunk * symbols + lane) * 2U;
                    const auto value = static_cast<GF::Element>(
                        (static_cast<GF::Element>(scalar[offset]) << 8U) |
                        scalar[offset + 1U]);
                    require(value == random_codewords[lane][lost][subchunk],
                            "bulk recovery big-endian encoded value mismatch");
                }
            }
        }
    }
    require_throws<std::invalid_argument>(
        [&] { repairer.recover_bulk_bytes_with_reader(
            0U, 1U, [](std::size_t, std::size_t) {
                static const std::array<std::uint8_t, 2> bytes{};
                return S::BulkByteView{bytes.data(), bytes.size()};
            }, {S::BulkRecoveryKernel::Optimized, 0U}); },
        "zero bulk recovery workers accepted");

    for (const auto lost : {0U, 4U}) {
        const auto& inputs = repairer.pipeline_inputs(lost);
        const auto symbols = 7U;
        std::vector<std::size_t> all_indices;
        std::vector<S::BulkByteView> all_views;
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            all_indices.push_back(index);
            const auto& value = bytes[inputs[index].chunk][inputs[index].subchunk];
            all_views.push_back({value.data(), value.size()});
        }
        const auto direct = repairer.recover_bulk_bytes_with_reader(
            lost, symbols, [&](std::size_t chunk, std::size_t subchunk) {
                const auto& value = bytes[chunk][subchunk];
                return S::BulkByteView{value.data(), value.size()};
            }, {S::BulkRecoveryKernel::Scalar, 1U});
        std::vector<std::uint8_t> sum(direct.size(), 0U);
        const std::size_t participant_count =
            (lost == 0U ? 12U : 11U) + 1U;
        for (std::size_t owner = 0; owner < participant_count; ++owner) {
            std::vector<std::size_t> indices;
            std::vector<S::BulkByteView> views;
            for (std::size_t index = owner; index < inputs.size(); index += participant_count) {
                indices.push_back(index);
                views.push_back(all_views[index]);
            }
            const auto partial = repairer.compute_partial_slice(
                lost, indices, views, symbols, S::BulkRecoveryKernel::Scalar);
            for (std::size_t i = 0; i < sum.size(); ++i) sum[i] ^= partial[i];
        }
        require(sum == direct, "pipeline partial XOR differs from direct recovery");
        require(std::any_of(inputs.begin(), inputs.end(), [](const auto& input) {
            return std::count_if(input.outputs.begin(), input.outputs.end(),
                [](GF::Element coefficient) { return coefficient != GF::kZero; }) > 1;
        }), "pipeline plan has no multi-output fanout input");
    }
    require_throws<std::invalid_argument>(
        [&] { repairer.bulk_work_estimate(W::Structure::kN); },
        "out-of-range bulk estimate accepted");
    std::size_t overflow_reader_calls = 0U;
    const auto overflow_reader = [&](std::size_t, std::size_t) {
        ++overflow_reader_calls;
        return S::BulkByteView{nullptr, 0U};
    };
    require_throws<std::invalid_argument>(
        [&] { repairer.recover_bulk_bytes_with_reader(
            0U, std::numeric_limits<std::size_t>::max() / 2U + 1U, overflow_reader); },
        "subchunk byte size overflow accepted");
    require(overflow_reader_calls == 0U, "reader called before subchunk overflow rejection");
    require_throws<std::invalid_argument>(
        [&] { repairer.recover_bulk_bytes_with_reader(
            0U, std::numeric_limits<std::size_t>::max() /
                    (2U * W::Structure::kAlpha) + 1U,
            overflow_reader); },
        "recovered byte size overflow accepted");
    require(overflow_reader_calls == 0U, "reader called before recovered-size overflow rejection");
    require_throws<std::invalid_argument>(
        [&] { repairer.recover_bulk_bytes_with_reader(0U, 0U, {}); },
        "invalid bulk reader accepted");
    require_throws<std::invalid_argument>(
        [&] { repairer.repair_with_reader(0U, {}); }, "empty reader accepted");
    require_throws<std::runtime_error>(
        [&] { repairer.recover_with_reader(0U, [](std::size_t, std::size_t) -> GF::Element {
            throw std::runtime_error("provider failure");
        }); }, "reader exception was not propagated");
}
}  // namespace

int main() {
    try {
        test_artifact_gate();
        test_solve_unique();
        W::ReferenceCodec::Encoder encoder(WISE_CODE_ARTIFACT_PATH);
        const auto codeword = make_codeword(encoder);
        test_decoder(encoder, codeword);
        test_single_repair(encoder, codeword);
        std::cout << "WiseCode Step 6 decoder and repair tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode Step 6 test failure: " << error.what() << '\n';
        return 1;
    }
}
