#include "encoder.h"
#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
void require(bool condition, const std::string &message) { if (!condition) throw std::runtime_error(message); }
std::vector<int> range(int begin, int end) { std::vector<int> result; for (int id = begin; id < end; ++id) result.push_back(id); return result; }
std::vector<int> flatten(const std::vector<std::pair<int, std::vector<int>>> &plan) { std::vector<int> result; for (const auto &entry : plan) result.insert(result.end(), entry.second.begin(), entry.second.end()); return result; }
}

int main()
{
    try {
        constexpr int k = 96, r = 3, z = 7, block_size = 4096;
        struct RepairCase { std::string name; int failed; std::vector<int> sources; };
        auto d0_sources = range(1, 24);
        d0_sources.push_back(k + r);
        const std::vector<RepairCase> cases = {
            {"D0", 0, d0_sources}, {"L0", 99, range(0, 24)}, {"G0", 96, range(0, 96)}};
        std::vector<std::vector<unsigned char>> blocks(k + r + z, std::vector<unsigned char>(block_size));
        std::mt19937 generator(0x414c3936u);
        std::uniform_int_distribution<int> distribution(0, 255);
        for (int id = 0; id < k; ++id) for (auto &value : blocks[id]) value = static_cast<unsigned char>(distribution(generator));
        std::vector<unsigned char *> data(k), parity(r + z);
        for (int id = 0; id < k; ++id) data[id] = blocks[id].data();
        for (int id = 0; id < r + z; ++id) parity[id] = blocks[k + id].data();
        ECProject::encode_alrc(k, r, z, data.data(), parity.data(), block_size);

        for (const auto &test_case : cases) {
            const auto plan = ECProject::get_recovery_group_and_block_ids("ALRC", k, r, z, test_case.failed);
            const auto sources = flatten(plan);
            require(sources == test_case.sources, test_case.name + " read set mismatch");
            require(std::find(sources.begin(), sources.end(), test_case.failed) == sources.end(), test_case.name + " source contains failure");
            std::vector<unsigned char> coefficients;
            require(ECProject::get_local_fill_plan(k, r, z, "ALRC", {test_case.failed}, sources, coefficients), test_case.name + " coefficient solve failed");
            require(coefficients.size() == sources.size(), test_case.name + " coefficient count mismatch");
            std::vector<unsigned char> direct(block_size, 0);
            for (size_t source = 0; source < sources.size(); ++source)
                for (int byte = 0; byte < block_size; ++byte)
                    direct[byte] ^= ECProject::gf_mul(coefficients[source], blocks[sources[source]][byte]);
            require(direct == blocks[test_case.failed], test_case.name + " direct recovery mismatch");
            std::vector<unsigned char *> source_ptrs;
            for (int source : sources) source_ptrs.push_back(blocks[source].data());
            std::vector<unsigned char> decoded(block_size, 0);
            ECProject::decode_alrc(k, r, z, static_cast<int>(sources.size()), &sources, source_ptrs.data(), decoded.data(), block_size, test_case.failed);
            require(decoded == blocks[test_case.failed], test_case.name + " decode mismatch");

            if (test_case.failed == 0) {
                const auto placement = ECProject::get_alrc_block_id_to_group_id(k, r, z);
                require(plan.size() > 1, "D0 must exercise grouped decoding");
                std::vector<unsigned char> combined(block_size, 0);
                for (const auto &[group_id, group_sources] : plan) {
                    std::vector<unsigned char *> group_ptrs;
                    for (int source : group_sources) {
                        require(placement.at(source) == group_id, "D0 source in wrong placement group");
                        group_ptrs.push_back(blocks[source].data());
                    }
                    std::vector<unsigned char> partial(block_size, 0);
                    ECProject::decode_alrc(k, r, z, static_cast<int>(group_sources.size()),
                                           &group_sources, group_ptrs.data(), partial.data(), block_size, 0);
                    for (int byte = 0; byte < block_size; ++byte)
                        combined[byte] ^= partial[byte];
                }
                require(combined == blocks[0], "D0 grouped decode mismatch");
            }
        }
        for (int failed = 0; failed < k + r + z; ++failed)
            if (failed != 0 && failed != 96 && failed != 99)
                require(ECProject::get_recovery_group_and_block_ids("ALRC", k, r, z, failed).empty(), "unsupported failure produced a plan");
        require(ECProject::get_recovery_group_and_block_ids("ALRC", 96, 2, 7, 99).empty(), "unsupported parameters produced a plan");
        std::cout << "ALRC k96 D0/L0/G0 single recovery verification passed" << std::endl;
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "ALRC k96 single repair verification failed: " << error.what() << std::endl;
        return 1;
    }
}
