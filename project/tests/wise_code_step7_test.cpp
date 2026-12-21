#include "wise_code/reference_decoder.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace GF = W::GF16;
namespace R = W::ReferenceCodec;
namespace D = W::ReferenceDecoder;
namespace S = W::SingleRepair;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

R::CodewordChunks make_codeword(R::Encoder& encoder) {
    R::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk) {
            data[chunk][subchunk] = static_cast<GF::Element>(
                (chunk * 811U + subchunk * 4051U + 0x2345U) & 0xFFFFU);
        }
    }
    const auto parity = encoder.encode(data);
    R::CodewordChunks codeword{};
    std::copy(data.begin(), data.end(), codeword.begin());
    std::copy(parity.begin(), parity.end(), codeword.begin() + W::Structure::kK);
    return codeword;
}

D::PartialCodeword partial_of(const R::CodewordChunks& codeword,
                              const std::vector<std::size_t>& lost) {
    D::PartialCodeword partial{};
    for (std::size_t chunk = 0; chunk < partial.size(); ++chunk) partial[chunk] = codeword[chunk];
    for (const auto chunk : lost) partial[chunk].reset();
    return partial;
}

void require_syndrome_zero(const R::Encoder& encoder, const R::CodewordChunks& codeword) {
    R::DataChunks data{};
    R::ParityChunks parity{};
    std::copy_n(codeword.begin(), data.size(), data.begin());
    std::copy_n(codeword.begin() + W::Structure::kK, parity.size(), parity.begin());
    require(encoder.verify_codeword(data, parity), "recovered codeword has nonzero syndrome");
}

void verify_plan(const S::RepairPlan& plan) {
    require(plan.helpers.size() == W::Structure::kN - 1U, "repair helper count mismatch");
    std::size_t sibling_helpers = 0U;
    std::size_t nonsibling_helpers = 0U;
    std::size_t total_elements = 0U;
    for (const auto& helper : plan.helpers) {
        require(helper.chunk != plan.lost_chunk, "lost chunk appears as its own helper");
        require(std::is_sorted(helper.subchunks.begin(), helper.subchunks.end()),
                "helper subchunks are not sorted");
        require(std::adjacent_find(helper.subchunks.begin(), helper.subchunks.end()) ==
                    helper.subchunks.end(),
                "helper subchunks are duplicated");
        const bool sibling = helper.chunk % W::Structure::kNMsr ==
                             plan.lost_chunk % W::Structure::kNMsr;
        const std::size_t expected_elements = sibling ? W::Structure::kAlpha : 4U;
        require(helper.subchunks.size() == expected_elements,
                "helper classification has incorrect traffic");
        sibling_helpers += sibling ? 1U : 0U;
        nonsibling_helpers += sibling ? 0U : 1U;
        total_elements += helper.subchunks.size();
    }
    const std::size_t expected_siblings =
        plan.lost_chunk % W::Structure::kNMsr < 4U ? 12U : 11U;
    const std::size_t expected_elements = expected_siblings == 12U ? 540U : 528U;
    require(sibling_helpers == expected_siblings, "sibling helper count mismatch");
    require(nonsibling_helpers == 99U - expected_siblings, "non-sibling helper count mismatch");
    require(total_elements == expected_elements && plan.total_elements == expected_elements,
            "repair element traffic mismatch");
    require(plan.total_bytes == 2U * expected_elements, "repair byte traffic mismatch");
    require(std::abs(plan.normalized_chunk_traffic -
                     static_cast<double>(expected_elements) / W::Structure::kAlpha) < 1e-12,
            "normalized repair traffic mismatch");
    for (const auto row : plan.selected_block_rows) {
        require(W::Structure::digit(row, plan.s) == plan.x, "selected repair row mismatch");
    }
}

void test_all_single_repairs(const R::Encoder& encoder,
                             const R::CodewordChunks& codeword) {
    S::Repairer repairer(WISE_CODE_ARTIFACT_PATH);
    for (std::size_t lost = 0; lost < W::Structure::kN; ++lost) {
        const auto result = repairer.repair(partial_of(codeword, {lost}), lost);
        verify_plan(result.plan);
        require(result.plan.lost_chunk == lost, "repair plan identifies the wrong lost chunk");
        for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
            require(result.recovered[subchunk] == codeword[lost][subchunk],
                    "single repair element mismatch");
        }
        auto filled = codeword;
        filled[lost] = result.recovered;
        require_syndrome_zero(encoder, filled);
    }
    std::cout << "single repair: 100/100 lost positions recovered; "
              << "residues 0-3 use 540 elements and residues 4-7 use 528 elements\n";
}

void test_all_fused_bulk_repairs(const R::Encoder& encoder) {
    const S::Repairer repairer(WISE_CODE_ARTIFACT_PATH);
    // Exercise both a scalar tail and a multi-task decode across two byte tiles.
    for (const std::size_t bytes : {94U, 65566U}) {
        std::vector<std::vector<std::uint8_t>> chunks(W::Structure::kK,
            std::vector<std::uint8_t>(W::Structure::kAlpha * bytes));
        std::uint32_t state = 123456789U;
        for (auto& chunk : chunks) {
            for (auto& byte : chunk) {
                state = state * 1664525U + 1013904223U;
                byte = static_cast<std::uint8_t>(state >> 24U);
            }
        }
        const auto parity = encoder.encode_bulk_bytes_with_reader(bytes / 2U,
            [&](std::size_t chunk, std::size_t subchunk) {
                return R::BulkByteView{chunks.at(chunk).data() + subchunk * bytes, bytes};
            }, 4U);
        chunks.insert(chunks.end(), parity.begin(), parity.end());
        for (std::size_t lost = 0; lost < chunks.size(); ++lost) {
            const auto reader = [&](std::size_t chunk, std::size_t subchunk) {
                require(chunk != lost, "bulk repair tried to read the lost chunk");
                return S::BulkByteView{chunks.at(chunk).data() + subchunk * bytes, bytes};
            };
            for (const auto kernel : {S::BulkRecoveryKernel::Simd,
                                     S::BulkRecoveryKernel::SimdFused4,
                                     S::BulkRecoveryKernel::SimdFused8}) {
                const auto recovered = repairer.recover_bulk_bytes_with_reader(
                    lost, bytes / 2U, reader, {kernel, 8U});
                require(recovered == chunks[lost], std::string(S::bulk_recovery_kernel_name(kernel)) +
                    " bulk mismatch at lost=" + std::to_string(lost) + " subchunk_bytes=" +
                    std::to_string(bytes));
            }
        }
    }
    std::cout << "bulk repair: all 100 lost positions match the original bytes\n";
}

class DeterministicRng {
public:
    explicit DeterministicRng(std::uint64_t seed) : state_(seed) {}

    std::uint64_t next() {
        state_ = state_ * 6364136223846793005ULL + 1442695040888963407ULL;
        return state_;
    }

    std::size_t bounded(std::size_t bound) {
        require(bound != 0U, "zero deterministic RNG bound");
        return static_cast<std::size_t>(next() % bound);
    }

private:
    std::uint64_t state_;
};

template <typename T>
void deterministic_shuffle(std::vector<T>& values, DeterministicRng& rng) {
    for (std::size_t i = values.size(); i > 1U; --i) {
        std::swap(values[i - 1U], values[rng.bounded(i)]);
    }
}

std::vector<std::size_t> data_in_group(std::size_t group) {
    std::vector<std::size_t> result;
    for (std::size_t chunk = 0; chunk < W::Structure::kK; ++chunk) {
        if (W::Structure::chunk_position(chunk).s == group) result.push_back(chunk);
    }
    return result;
}

std::vector<std::size_t> choose(std::vector<std::size_t> pool, std::size_t count,
                                DeterministicRng& rng) {
    require(count <= pool.size(), "sample request exceeds candidate pool");
    deterministic_shuffle(pool, rng);
    pool.resize(count);
    return pool;
}

enum class Content { kAllData, kMixed, kAllParity };
enum class Grouping { kSameGroup, kCrossGroup };

struct RecoveryCase {
    std::vector<std::size_t> lost;
    Content content;
    Grouping grouping;
};

std::string key_of(const std::vector<std::size_t>& chunks) {
    auto sorted = chunks;
    std::sort(sorted.begin(), sorted.end());
    std::string key;
    for (const auto chunk : sorted) key += std::to_string(chunk) + ",";
    return key;
}

bool add_sample(std::vector<RecoveryCase>& cases, std::set<std::string>& keys,
                std::vector<std::size_t> lost, Content content, Grouping grouping,
                DeterministicRng& rng) {
    deterministic_shuffle(lost, rng);
    if (!keys.insert(key_of(lost)).second) return false;
    cases.push_back({std::move(lost), content, grouping});
    return true;
}

std::vector<RecoveryCase> make_recovery_cases() {
    constexpr std::size_t kSamplesPerMainCategory = 12U;
    DeterministicRng rng(0x5EED1234C0FFEEULL);
    const auto group0_data = data_in_group(0U);
    const auto group1_data = data_in_group(1U);
    std::vector<std::size_t> all_data(W::Structure::kK);
    for (std::size_t i = 0; i < all_data.size(); ++i) all_data[i] = i;
    const std::vector<std::size_t> parity{96U, 97U, 98U, 99U};
    std::vector<RecoveryCase> cases;
    std::set<std::string> keys;

    for (const std::size_t erasures : {2U, 3U, 4U}) {
        for (std::size_t added = 0; added < kSamplesPerMainCategory;) {
            const auto& pool = added % 2U == 0U ? group0_data : group1_data;
            if (add_sample(cases, keys, choose(pool, erasures, rng),
                           Content::kAllData, Grouping::kSameGroup, rng)) ++added;
        }
        for (std::size_t added = 0; added < kSamplesPerMainCategory;) {
            std::vector<std::size_t> lost{choose(group0_data, 1U, rng)[0],
                                          choose(group1_data, 1U, rng)[0]};
            auto extra = choose(all_data, erasures - 2U, rng);
            for (const auto chunk : extra) {
                if (std::find(lost.begin(), lost.end(), chunk) == lost.end()) lost.push_back(chunk);
            }
            while (lost.size() < erasures) {
                const auto chunk = all_data[rng.bounded(all_data.size())];
                if (std::find(lost.begin(), lost.end(), chunk) == lost.end()) lost.push_back(chunk);
            }
            if (add_sample(cases, keys, std::move(lost), Content::kAllData,
                           Grouping::kCrossGroup, rng)) ++added;
        }
        for (std::size_t added = 0; added < kSamplesPerMainCategory;) {
            std::vector<std::size_t> lost{parity[rng.bounded(parity.size())]};
            auto data = choose(group0_data, erasures - 1U, rng);
            lost.insert(lost.end(), data.begin(), data.end());
            if (add_sample(cases, keys, std::move(lost), Content::kMixed,
                           Grouping::kSameGroup, rng)) ++added;
        }
        for (std::size_t added = 0; added < kSamplesPerMainCategory;) {
            std::vector<std::size_t> lost{parity[rng.bounded(parity.size())]};
            auto data = choose(group1_data, erasures - 1U, rng);
            lost.insert(lost.end(), data.begin(), data.end());
            if (add_sample(cases, keys, std::move(lost), Content::kMixed,
                           Grouping::kCrossGroup, rng)) ++added;
        }
        for (std::size_t mask = 0U; mask < (1U << parity.size()); ++mask) {
            std::vector<std::size_t> lost;
            for (std::size_t bit = 0; bit < parity.size(); ++bit) {
                if ((mask & (1U << bit)) != 0U) lost.push_back(parity[bit]);
            }
            if (lost.size() == erasures) {
                require(add_sample(cases, keys, std::move(lost), Content::kAllParity,
                                   Grouping::kSameGroup, rng),
                        "all-parity sample unexpectedly duplicated");
            }
        }
    }
    return cases;
}

struct CategoryKey {
    std::size_t erasures;
    Content content;
    Grouping grouping;

    bool operator<(const CategoryKey& other) const {
        if (erasures != other.erasures) return erasures < other.erasures;
        if (content != other.content) return content < other.content;
        return grouping < other.grouping;
    }

    bool operator==(const CategoryKey& other) const {
        return erasures == other.erasures && content == other.content &&
               grouping == other.grouping;
    }
};

const char* content_name(Content content) {
    switch (content) {
        case Content::kAllData: return "all-data";
        case Content::kMixed: return "mixed";
        case Content::kAllParity: return "all-parity";
    }
    return "unknown";
}

const char* grouping_name(Grouping grouping) {
    return grouping == Grouping::kSameGroup ? "same-group" : "cross-group";
}

void test_sampled_decoder(const R::Encoder& encoder,
                          const R::CodewordChunks& codeword) {
    D::Decoder decoder(WISE_CODE_ARTIFACT_PATH);
    const auto cases = make_recovery_cases();
    std::map<CategoryKey, std::size_t> counts;
    std::set<std::string> observed;
    for (const auto& test_case : cases) {
        require(observed.insert(key_of(test_case.lost)).second,
                "recovery sample set is not globally unique");
        const auto recovered = decoder.decode(partial_of(codeword, test_case.lost), test_case.lost);
        require(recovered.size() == test_case.lost.size(), "decoder result count mismatch");
        auto filled = codeword;
        for (std::size_t i = 0; i < test_case.lost.size(); ++i) {
            for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
                require(recovered[i][subchunk] == codeword[test_case.lost[i]][subchunk],
                        "sampled decoder element or result order mismatch");
            }
            filled[test_case.lost[i]] = recovered[i];
        }
        require_syndrome_zero(encoder, filled);
        ++counts[{test_case.lost.size(), test_case.content, test_case.grouping}];
    }

    const std::map<CategoryKey, std::size_t> expected{
        {{2U, Content::kAllData, Grouping::kSameGroup}, 12U},
        {{2U, Content::kAllData, Grouping::kCrossGroup}, 12U},
        {{2U, Content::kMixed, Grouping::kSameGroup}, 12U},
        {{2U, Content::kMixed, Grouping::kCrossGroup}, 12U},
        {{2U, Content::kAllParity, Grouping::kSameGroup}, 6U},
        {{3U, Content::kAllData, Grouping::kSameGroup}, 12U},
        {{3U, Content::kAllData, Grouping::kCrossGroup}, 12U},
        {{3U, Content::kMixed, Grouping::kSameGroup}, 12U},
        {{3U, Content::kMixed, Grouping::kCrossGroup}, 12U},
        {{3U, Content::kAllParity, Grouping::kSameGroup}, 4U},
        {{4U, Content::kAllData, Grouping::kSameGroup}, 12U},
        {{4U, Content::kAllData, Grouping::kCrossGroup}, 12U},
        {{4U, Content::kMixed, Grouping::kSameGroup}, 12U},
        {{4U, Content::kMixed, Grouping::kCrossGroup}, 12U},
        {{4U, Content::kAllParity, Grouping::kSameGroup}, 1U},
    };
    require(counts == expected, "sampled decoder category counts changed");
    std::size_t total = 0U;
    for (const auto& entry : counts) {
        std::cout << "decoder samples: erasures=" << entry.first.erasures
                  << " content=" << content_name(entry.first.content)
                  << " grouping=" << grouping_name(entry.first.grouping)
                  << " count=" << entry.second << '\n';
        total += entry.second;
    }
    require(total == 155U, "sampled decoder total changed");
    std::cout << "decoder samples total: " << total
              << " unique deterministic end-to-end cases\n";
}

}  // namespace

int main() {
    try {
        R::Encoder encoder(WISE_CODE_ARTIFACT_PATH);
        const auto codeword = make_codeword(encoder);
        require_syndrome_zero(encoder, codeword);
        test_all_single_repairs(encoder, codeword);
        test_sampled_decoder(encoder, codeword);
        if constexpr (W::Structure::kN == 100U) test_all_fused_bulk_repairs(encoder);
        std::cout << "WiseCode Step 7 coverage tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode Step 7 test failure: " << error.what() << '\n';
        return 1;
    }
}
