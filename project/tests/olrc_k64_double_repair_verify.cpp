#include "encoder.h"
#include "repair_benchmark_plan.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

namespace {
using ECProject::RepairBenchmark::DoubleRepairCase;
using ECProject::RepairBenchmark::RepairTask;

void require(bool condition, const std::string &message)
{
    if (!condition) throw std::runtime_error(message);
}

std::vector<int> range(int first, int last)
{
    return ECProject::RepairBenchmark::inclusive_range(first, last);
}

void require_task(const RepairTask &actual, const std::vector<int> &failed,
                  const std::vector<int> &sources)
{
    require(actual.failed_block_ids == failed, "failed block order mismatch");
    require(actual.source_block_ids == sources, "source block order mismatch");
    require(actual.failed_block_ids.front() == failed.front(), "owner proxy mismatch");
    require(std::unordered_set<int>(sources.begin(), sources.end()).size() == sources.size(),
            "source list contains duplicates");
}

void verify_plan(const std::vector<DoubleRepairCase> &cases)
{
    const std::vector<std::string> names = {"L0+L1", "L0+L2", "L0+L4", "G0+L4"};
    require(cases.size() == names.size(), "case count mismatch");

    auto l0_l1 = range(0, 20);
    l0_l1.insert(l0_l1.end(), {64, 65, 66});
    auto l0_l2 = range(0, 41);
    l0_l2.insert(l0_l2.end(), {64, 65, 66});
    auto l0_l4 = range(0, 20);
    const auto last_group = range(42, 63);
    l0_l4.insert(l0_l4.end(), last_group.begin(), last_group.end());
    l0_l4.insert(l0_l4.end(), {64, 65, 66});
    const std::vector<std::vector<int>> failed = {{67, 68}, {67, 69}, {67, 71}, {64, 71}};
    const std::vector<std::vector<int>> sources = {l0_l1, l0_l2, l0_l4, range(0, 63)};

    for (size_t index = 0; index < cases.size(); ++index) {
        require(cases[index].failed_name == names[index], "case order mismatch");
        require(cases[index].tasks.size() == 1, names[index] + " must use one shared task");
        require(!cases[index].sum_task_times, names[index] + " must use wall timing");
        require_task(cases[index].tasks.front(), failed[index], sources[index]);
    }
}
} // namespace

int main()
{
    try {
        constexpr int k = 64, r = 3, z = 5, block_size = 4096;
        const auto cases = ECProject::RepairBenchmark::make_olrc_k64_double_block_cases();
        verify_plan(cases);

        std::vector<std::vector<unsigned char>> blocks(k + r + z,
                                                       std::vector<unsigned char>(block_size));
        std::mt19937 generator(0x4f4c4436u);
        for (int id = 0; id < k; ++id)
            for (auto &value : blocks[id]) value = static_cast<unsigned char>(generator());
        std::vector<unsigned char *> data(k), parity(r + z);
        for (int id = 0; id < k; ++id) data[id] = blocks[id].data();
        for (int id = 0; id < r + z; ++id) parity[id] = blocks[k + id].data();
        ECProject::encode_olrc(k, r, z, data.data(), parity.data(), block_size);
        const auto original = blocks;

        for (const auto &test_case : cases) {
            const auto &task = test_case.tasks.front();
            std::unordered_set<int> failed(task.failed_block_ids.begin(),
                                           task.failed_block_ids.end());
            require(failed.size() == 2, "case must contain two distinct failures");
            require(std::unordered_set<int>(task.source_block_ids.begin(),
                                            task.source_block_ids.end()).size() ==
                        task.source_block_ids.size(),
                    test_case.failed_name + " source list contains duplicates");
            for (int source : task.source_block_ids)
                require(failed.count(source) == 0, "source contains failed block");

            std::vector<unsigned char> coefficients;
            require(ECProject::get_local_fill_plan(k, r, z, "OLRC",
                    task.failed_block_ids, task.source_block_ids, coefficients),
                    test_case.failed_name + " coefficient solve failed");
            const int rows = static_cast<int>(task.failed_block_ids.size());
            const int columns = static_cast<int>(task.source_block_ids.size());
            require(rows == 2 && coefficients.size() == static_cast<size_t>(rows * columns),
                    "coefficient matrix size mismatch");

            for (int id : task.failed_block_ids)
                std::fill(blocks[id].begin(), blocks[id].end(), 0);
            std::vector<unsigned char *> inputs;
            for (int source : task.source_block_ids) inputs.push_back(blocks[source].data());
            std::vector<std::vector<unsigned char>> avx2(rows,
                                                         std::vector<unsigned char>(block_size));
            std::vector<unsigned char *> outputs;
            for (auto &output : avx2) outputs.push_back(output.data());
            std::vector<unsigned char> tables(static_cast<size_t>(rows) * columns * 32);
            ECProject::ec_init_tables(columns, rows, coefficients.data(), tables.data());
            ECProject::ec_encode_data_avx2(block_size, columns, rows, tables.data(),
                                           inputs.data(), outputs.data());

            std::vector<std::vector<unsigned char>> scalar(rows,
                                                            std::vector<unsigned char>(block_size));
            for (int row = 0; row < rows; ++row)
                for (int column = 0; column < columns; ++column)
                    for (int byte = 0; byte < block_size; ++byte)
                        scalar[row][byte] ^= ECProject::gf_mul(
                            coefficients[row * columns + column],
                            blocks[task.source_block_ids[column]][byte]);

            for (int row = 0; row < rows; ++row) {
                const int id = task.failed_block_ids[row];
                require(avx2[row] == original[id], test_case.failed_name + " AVX2 mismatch");
                require(scalar[row] == original[id], test_case.failed_name + " scalar mismatch");
                blocks[id] = avx2[row];
            }
            require(blocks == original, test_case.failed_name + " whole stripe mismatch");
        }
        std::cout << "OLRC k64 double repair verification passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "OLRC k64 double repair verification failed: " << error.what() << '\n';
        return 1;
    }
}
