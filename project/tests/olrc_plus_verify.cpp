#include "encoder.h"

#include <algorithm>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(bool condition, const std::string &message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::vector<int> range(int begin, int end)
{
    std::vector<int> ids(end - begin);
    std::iota(ids.begin(), ids.end(), begin);
    return ids;
}

void verify_olrc_plus()
{
    using namespace ECProject;
    constexpr int k = 96, r = 3, z = 7, n = k + r + z, size = 64;
    const std::vector<std::pair<int, int>> bounds = {
        {0, 14}, {14, 28}, {28, 42}, {42, 56}, {56, 70}, {70, 83}, {83, 96}};
    check(get_optimal_lrc_local_group_bounds(k, z, true) == bounds, "OLRC+ group bounds");
    std::vector<unsigned char> matrix(n * k), original((k + r + 4) * k), weights(k);
    gen_optimal_lrc_matrix(matrix.data(), k, r, z, true);
    gen_optimal_lrc_matrix(original.data(), k, r, 4);
    gf_gen_local_vector(weights.data(), k, r);
    check(std::equal(matrix.begin(), matrix.begin() + (k + r) * k, original.begin()),
          "OLRC+ changed OptimalLRC global rows");

    alignas(32) unsigned char blocks[n][size]{};
    std::vector<unsigned char *> ptrs;
    for (auto &block : blocks)
        ptrs.push_back(block);
    std::mt19937 rng(0x4f4c5243);
    for (int data = 0; data < k; ++data)
        for (auto &byte : blocks[data])
            byte = static_cast<unsigned char>(rng());
    encode_optimal_lrc(k, r, z, ptrs.data(), ptrs.data() + k, size, true);
    for (int col = 0; col < k; ++col)
        for (int g = 0; g < r; ++g)
            check(matrix[(k + g) * k + col] != 0, "OLRC+ global must use every data block");
    for (int group = 0; group < z; ++group) {
        const auto [begin, end] = bounds[group];
        const int local = k + r + group;
        for (int byte = 0; byte < size; ++byte) {
            unsigned char expected = blocks[k][byte] ^ blocks[k + 1][byte] ^ blocks[k + 2][byte];
            for (int data = begin; data < end; ++data)
                expected ^= gf_mul(weights[data], blocks[data][byte]);
            check(blocks[local][byte] == expected, "OLRC+ weighted local parity equation");
        }
    }
    const auto placement = get_optimal_lrc_block_id_to_group_id(k, r, z, true);
    check(placement.size() == n, "OLRC+ placement block count");
    for (int failed = 0; failed < n; ++failed) {
        int group = failed >= k + r ? failed - k - r : 0;
        if (failed < k)
            while (failed >= bounds[group].second)
                ++group;
        check(get_block_id_to_local_group_id("OLRC+", k, r, z, failed) == group,
              "OLRC+ logical group mismatch");
        auto expected = range(bounds[group].first, bounds[group].second);
        const auto globals = range(k, k + r);
        expected.insert(expected.end(), globals.begin(), globals.end());
        if (failed < k + r) {
            expected.erase(std::find(expected.begin(), expected.end(), failed));
            expected.push_back(k + r + group);
        }
        auto plan = get_recovery_group_and_block_ids("OLRC+", k, r, z, failed);
        std::vector<int> actual;
        unsigned char result[size]{};
        for (const auto &[placement_group, ids] : plan) {
            std::vector<unsigned char *> sources;
            for (int source : ids) {
                actual.push_back(source);
                sources.push_back(ptrs[source]);
                check(placement.at(source) == placement_group, "OLRC+ repair source placement mismatch");
            }
            alignas(32) unsigned char partial[size]{};
            decode_optimal_lrc(k, r, z, static_cast<int>(ids.size()), &ids, sources.data(),
                               partial, size, failed, true);
            for (int byte = 0; byte < size; ++byte)
                result[byte] ^= partial[byte];
        }
        std::sort(actual.begin(), actual.end());
        check(actual == expected, "OLRC+ exact repair helpers mismatch");
        check(std::equal(result, result + size, blocks[failed]), "OLRC+ repair bytes mismatch");
    }
    check(select_two_block_recovery_mode("OLRC+", k, r, z, 95, 97) == TwoBlockRecoveryMode::GlobalThenSingle &&
          first_global_then_single_target("OLRC+", k, r, 95, 97) == 97 &&
          first_global_then_single_target("OLRC+", k, r, 97, 95) == 97,
          "OLRC+ mixed failure must recover the missing global first");
    std::vector<unsigned char> coefficients;
    for (int group : {5, 0}) {
        const int failed = k + r + group;
        auto sources = range(bounds[group].first, bounds[group].second);
        sources.insert(sources.end(), {k, k + 1, k + 2});
        const std::string label = "OLRC+ L" + std::to_string(group);
        if (!get_local_fill_plan(k, r, z, "OLRC+", {failed}, sources, coefficients) ||
            coefficients.size() != sources.size()) {
            check(false, label + " cannot recover from benchmark sources");
            continue;
        }
        unsigned char recovered[size]{};
        for (size_t i = 0; i < sources.size(); ++i)
            for (int byte = 0; byte < size; ++byte)
                recovered[byte] ^= gf_mul(coefficients[i], blocks[sources[i]][byte]);
        check(std::equal(recovered, recovered + size, blocks[failed]), label + " benchmark repair bytes mismatch");
    }
    check(get_local_fill_plan(k, r, z, "OLRC+", {96, 97, 98, 99}, range(0, k), coefficients),
          "OLRC+ shared four-parity recovery must be solvable from all data");
}

} // namespace

int main()
{
    verify_olrc_plus();
    if (failures == 0)
        std::cout << "OLRC+ verification passed\n";
    return failures == 0 ? 0 : 1;
}
