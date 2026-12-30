#include "encoder.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
void require(bool condition, const char *message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void verify()
{
    using namespace ECProject;
    constexpr int k = 96, r = 3, z = 7, n = k + r + z, size = 64;
    const std::vector<std::pair<int, int>> bounds = {
        {0, 15}, {15, 29}, {29, 43}, {43, 57}, {57, 71}, {71, 85}, {85, 99}};
    require(get_uniform_lrc_data_like_group_bounds(k, r, z, true) == bounds, "wrong local bounds");

    std::vector<unsigned char> matrix(n * k), original((k + r + 4) * k), weights(k);
    gen_uniform_lrc_matrix(matrix.data(), k, r, z, true);
    gen_uniform_lrc_matrix(original.data(), k, r, 4);
    gf_gen_local_vector(weights.data(), k, r);
    require(std::equal(matrix.begin(), matrix.begin() + (k + r) * k, original.begin()),
            "global generator rows changed");
    for (int g = k; g < k + r; ++g)
        for (int d = 0; d < k; ++d)
            require(matrix[g * k + d] != 0, "global parity omits a data block");

    alignas(32) unsigned char blocks[n][size]{};
    std::vector<unsigned char *> ptrs;
    for (auto &block : blocks)
        ptrs.push_back(block);
    std::mt19937 rng(0x554c5243);
    for (int data = 0; data < k; ++data)
        for (auto &byte : blocks[data])
            byte = static_cast<unsigned char>(rng());
    encode_uniform_lrc(k, r, z, ptrs.data(), ptrs.data() + k, size, true);

    const auto placement = get_uniform_lrc_block_id_to_group_id(k, r, z, true);
    require(placement.size() == n, "placement does not cover the stripe");
    for (int group = 0; group < z; ++group) {
        const auto [begin, end] = bounds[group];
        const int local = k + r + group;
        for (int byte = 0; byte < size; ++byte) {
            unsigned char expected = 0;
            for (int id = begin; id < end; ++id)
                expected ^= id < k ? gf_mul(weights[id], blocks[id][byte]) : blocks[id][byte];
            require(blocks[local][byte] == expected, "local parity does not match its group equation");
        }
        std::vector<int> members(end - begin);
        std::iota(members.begin(), members.end(), begin);
        members.push_back(local);
        for (int failed : members) {
            require(get_block_id_to_local_group_id("ULRC+", k, r, z, failed) == group,
                    "wrong logical repair group");
            auto expected = members;
            expected.erase(std::find(expected.begin(), expected.end(), failed));
            const auto plan = get_recovery_group_and_block_ids("ULRC+", k, r, z, failed);
            std::vector<int> actual;
            unsigned char result[size]{};
            for (const auto &[placement_group, ids] : plan) {
                std::vector<unsigned char *> sources;
                for (int source : ids) {
                    require(placement.at(source) == placement_group, "inconsistent source placement");
                    actual.push_back(source);
                    sources.push_back(ptrs[source]);
                }
                alignas(32) unsigned char partial[size]{};
                decode_uniform_lrc(k, r, z, static_cast<int>(ids.size()), &ids, sources.data(),
                                   partial, size, failed);
                for (int byte = 0; byte < size; ++byte)
                    result[byte] ^= partial[byte];
            }
            std::sort(actual.begin(), actual.end());
            require(actual == expected, "wrong single-block repair sources");
            require(std::equal(result, result + size, blocks[failed]), "single-block repair bytes differ");
        }
    }
    std::vector<int> all_data(k);
    std::iota(all_data.begin(), all_data.end(), 0);
    std::vector<unsigned char> coefficients;
    for (const auto &[failed, begin, end] :
         {std::array<int, 3>{100, 15, 29}, std::array<int, 3>{99, 0, 15}}) {
        std::vector<int> sources(end - begin);
        std::iota(sources.begin(), sources.end(), begin);
        require(get_local_fill_plan(k, r, z, "ULRC+", {failed}, sources, coefficients),
                "cannot solve ULRC+ single benchmark repair coefficients");
        require(coefficients.size() == sources.size(), "wrong single repair coefficient count");
        unsigned char recovered[size]{};
        for (size_t i = 0; i < sources.size(); ++i)
            for (int byte = 0; byte < size; ++byte)
                recovered[byte] ^= gf_mul(coefficients[i], blocks[sources[i]][byte]);
        require(std::equal(recovered, recovered + size, blocks[failed]),
                "single benchmark repair bytes differ");
    }
    require(get_local_fill_plan(k, r, z, "ULRC+", {96, 97, 98, 105}, all_data, coefficients),
            "all globals and the last local parity must be recoverable from data");
}
} // namespace

int main()
{
    try {
        verify();
        std::cout << "ULRC+ verification passed\n";
    } catch (const std::exception &error) {
        std::cerr << "ULRC+ verification failed: " << error.what() << '\n';
        return 1;
    }
}
