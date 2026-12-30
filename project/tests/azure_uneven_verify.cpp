#include "encoder.h"
#include "lrc.h"
#include "repair_benchmark_plan.h"

#include <algorithm>
#include <iostream>
#include <numeric>
#include <string>
#include <tuple>
#include <unordered_map>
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
    std::vector<int> result(end - begin);
    std::iota(result.begin(), result.end(), begin);
    return result;
}

void verify_new_case(int k, int r, int z, const std::vector<int> &expected_sizes)
{
    const int rows = k + r + z;
    std::vector<unsigned char> matrix(static_cast<size_t>(rows) * k, 0);
    ECProject::gen_azure_lrc_matrix(matrix.data(), k, r, z);

    check(ECProject::get_azure_lrc_local_group_sizes(k, z) == expected_sizes,
          "unexpected local group sizes for k=" + std::to_string(k));
    const auto bounds = ECProject::get_azure_lrc_local_group_bounds(k, z);
    int offset = 0;
    for (int group = 0; group < z; ++group) {
        check(bounds[group] == std::make_pair(offset, offset + expected_sizes[group]),
              "unexpected local group bounds for k=" + std::to_string(k));
        offset += expected_sizes[group];
    }

    for (int global = 0; global < 3; ++global)
        for (int data = 0; data < k; ++data)
            check(matrix[static_cast<size_t>(k + global) * k + data] != 0,
                  "global row has zero data coefficient");

    for (int group = 0; group < z; ++group) {
        const int local_id = k + r + group;
        for (int data = 0; data < k; ++data) {
            const bool covered = data >= bounds[group].first && data < bounds[group].second;
            check(matrix[static_cast<size_t>(local_id) * k + data] == (covered ? 1 : 0),
                  "local row coverage mismatch");
            check(ECProject::get_azurelrc_block_id_to_local_group_id(k, r, z, data) ==
                      std::find_if(bounds.begin(), bounds.end(), [data](const auto &bound) {
                          return data >= bound.first && data < bound.second;
                      }) - bounds.begin(),
                  "data-to-local mapping mismatch");
        }
        check(ECProject::get_azurelrc_block_id_to_local_group_id(k, r, z, local_id) == group,
              "local parity mapping mismatch");

        std::vector<unsigned char> coeffs;
        check(ECProject::get_local_fill_plan(k, r, z, "AzureLRC", {local_id},
                                             range(bounds[group].first, bounds[group].second), coeffs),
              "local parity repair plan is not solvable");
        check(std::all_of(coeffs.begin(), coeffs.end(), [](unsigned char value) { return value == 1; }),
              "local parity repair coefficients are not XOR");
    }

    check(ECProject::get_azurelrc_block_id_to_local_group_id(k, r, z, k) == -1,
          "global parity should not map to a local group");
    std::vector<unsigned char> coeffs;
    const auto all_data = range(0, k);
    check(ECProject::get_local_fill_plan(k, r, z, "AzureLRC", {k}, all_data, coeffs),
          "G0 repair plan is not solvable");
    check(ECProject::get_local_fill_plan(k, r, z, "AzureLRC", {k, k + 1}, all_data, coeffs),
          "G0+G1 repair plan is not solvable");

    const auto groups = ECProject::get_azurelrc_group_id_to_block_ids(k, r, z);
    const auto block_to_group = ECProject::get_azurelrc_block_id_to_group_id(k, r, z);
    check(static_cast<int>(block_to_group.size()) == rows, "placement omits or duplicates blocks");
    for (const auto &entry : groups)
        for (int block : entry.second)
            check(block_to_group.at(block) == entry.first, "placement maps disagree");
}

void verify_alrc_plus()
{
    using namespace ECProject;
    constexpr int k = 96, r = 3, z = 7, n = k + r + z, block_size = 64;
    const std::vector<std::pair<int, int>> bounds = {
        {0, 14}, {14, 28}, {28, 42}, {42, 56}, {56, 70}, {70, 83}, {83, 96}};
    check(get_azure_lrc_local_group_bounds(k, z, true) == bounds, "ALRC+ group bounds");

    std::vector<unsigned char> matrix(n * k), azure((k + r + 4) * k);
    gen_azure_lrc_matrix(matrix.data(), k, r, z, true);
    gen_azure_lrc_matrix(azure.data(), k, r, 4);
    check(std::equal(matrix.begin(), matrix.begin() + (k + r) * k, azure.begin()),
          "ALRC+ must keep the original AzureLRC identity and global rows");
    for (int block = k; block < n; ++block)
        for (int data = 0; data < k; ++data) {
            const auto [begin, end] = block < k + r ? std::make_pair(0, k) : bounds[block - k - r];
            const bool in_group = data >= begin && data < end;
            const auto coef = matrix[block * k + data];
            check(block < k + r ? coef != 0 : coef == static_cast<int>(in_group),
                  "ALRC+ parity row has incorrect support");
        }

    alignas(32) unsigned char blocks[n][block_size]{};
    std::vector<unsigned char *> ptrs;
    for (auto &block : blocks)
        ptrs.push_back(block);
    for (int id = 0; id < k; ++id)
        for (int byte = 0; byte < block_size; ++byte)
            blocks[id][byte] = static_cast<unsigned char>(id * 73 + byte * 31 + id * byte);
    encode_azure_lrc(k, r, z, ptrs.data(), ptrs.data() + k, block_size, true);

    const auto placement = get_azurelrc_block_id_to_group_id(k, r, z, true);
    check(placement.size() == n, "ALRC+ placement must map all 106 blocks");
    for (int failed = 0; failed < n; ++failed) {
        auto expected = range(0, k);
        const int local = get_block_id_to_local_group_id("ALRC+", k, r, z, failed);
        if (failed < k || failed >= k + r) {
            const auto it = std::find_if(bounds.begin(), bounds.end(), [&](const auto &b) {
                return failed >= b.first && failed < b.second;
            });
            const int group = failed < k ? static_cast<int>(it - bounds.begin()) : failed - k - r;
            check(local == group, "ALRC+ local group ID");
            const auto [begin, end] = bounds[group];
            expected = range(begin, end);
            if (failed < k) {
                expected.erase(std::find(expected.begin(), expected.end(), failed));
                expected.push_back(k + r + group);
            }
        } else {
            check(local == -1, "ALRC+ global parity belongs to no local group");
        }
        const auto plan = get_recovery_group_and_block_ids("ALRC+", k, r, z, failed);
        std::vector<int> actual;
        unsigned char result[block_size]{};
        for (const auto &[group, ids] : plan) {
            std::vector<unsigned char *> sources;
            for (int source : ids) {
                check(placement.at(source) == group, "ALRC+ repair group differs from placement");
                actual.push_back(source);
                sources.push_back(ptrs[source]);
            }
            unsigned char partial[block_size]{};
            decode_azure_lrc(k, r, z, static_cast<int>(ids.size()), &ids, sources.data(),
                             partial, block_size, failed, true);
            for (int byte = 0; byte < block_size; ++byte)
                result[byte] ^= partial[byte];
        }
        std::sort(actual.begin(), actual.end());
        check(actual == expected, "ALRC+ repair helpers mismatch for block " + std::to_string(failed));
        check(std::equal(result, result + block_size, blocks[failed]),
              "ALRC+ repair bytes mismatch for block " + std::to_string(failed));
    }
}

void verify_benchmark_failure_types()
{
    using ECProject::RepairBenchmark::is_supported_failure_type;

    check(is_supported_failure_type("single"),
          "benchmark must accept failure type single");
    check(is_supported_failure_type("double"),
          "benchmark must accept failure type double");
    check(is_supported_failure_type("triple"),
          "benchmark must accept failure type triple");
    check(!is_supported_failure_type("multi"),
          "benchmark must reject legacy failure type multi");
    check(is_supported_failure_type("quadruple"),
          "benchmark must accept failure type quadruple");
    check(!is_supported_failure_type("quintuple"),
          "benchmark must reject unimplemented failure type quintuple");
}

void verify_k64_benchmark_single_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_uneven_single_block_cases(64, 3, 3);
    const std::vector<std::string> expected_names = {"L0", "L2", "G0"};
    const std::vector<int> expected_failed_ids = {67, 69, 64};
    const std::vector<std::vector<int>> expected_sources = {
        range(0, 21), range(42, 64), range(0, 64)};

    check(cases.size() == expected_names.size(),
          "k=64 benchmark single plan must contain exactly three cases");
    if (cases.size() != expected_names.size())
        return;

    for (size_t i = 0; i < cases.size(); ++i) {
        check(cases[i].failed_name == expected_names[i],
              "k=64 benchmark case name or order mismatch");
        check(cases[i].failed_block_id == expected_failed_ids[i],
              "k=64 benchmark failed block ID mismatch");
        check(cases[i].source_block_ids == expected_sources[i],
              "k=64 benchmark source range mismatch");

        std::vector<unsigned char> coeffs;
        check(ECProject::get_local_fill_plan(64, 3, 3, "AzureLRC",
                                             {cases[i].failed_block_id},
                                             cases[i].source_block_ids, coeffs),
              "k=64 benchmark case is not recoverable: " + cases[i].failed_name);
    }
}

void verify_double_task_recoverable(int k, int r, int z,
                                    const ECProject::RepairBenchmark::RepairTask &task,
                                    const std::string &case_name)
{
    std::vector<unsigned char> coefficients;
    check(ECProject::get_local_fill_plan(k, r, z, "AzureLRC",
                                         task.failed_block_ids,
                                         task.source_block_ids, coefficients),
          "double repair task is not recoverable: " + case_name);
}

void verify_k64_benchmark_double_cases()
{
    using ECProject::RepairBenchmark::DoubleRepairCase;
    using ECProject::RepairBenchmark::RepairTask;

    const auto cases = ECProject::RepairBenchmark::make_azure_double_block_cases(64);
    const std::vector<DoubleRepairCase> expected = {
        {"L0+L1", {RepairTask{{67}, range(0, 21)}, RepairTask{{68}, range(21, 42)}}},
        {"L0+L2", {RepairTask{{67}, range(0, 21)}, RepairTask{{69}, range(42, 64)}}},
        {"G0+G1", {RepairTask{{64, 65}, range(0, 64)}}},
    };

    check(cases.size() == expected.size(),
          "k=64 benchmark double plan must contain exactly three cases");
    if (cases.size() != expected.size())
        return;

    for (size_t case_index = 0; case_index < cases.size(); ++case_index) {
        const auto &actual_case = cases[case_index];
        const auto &expected_case = expected[case_index];
        check(actual_case.failed_name == expected_case.failed_name,
              "k=64 double case name or order mismatch");
        check(actual_case.tasks.size() == expected_case.tasks.size(),
              "k=64 double case task count mismatch: " + expected_case.failed_name);
        if (actual_case.tasks.size() != expected_case.tasks.size())
            continue;
        for (size_t task_index = 0; task_index < actual_case.tasks.size(); ++task_index) {
            const auto &actual_task = actual_case.tasks[task_index];
            const auto &expected_task = expected_case.tasks[task_index];
            check(actual_task.failed_block_ids == expected_task.failed_block_ids,
                  "k=64 double failed IDs mismatch: " + expected_case.failed_name);
            check(actual_task.source_block_ids == expected_task.source_block_ids,
                  "k=64 double sources mismatch: " + expected_case.failed_name);
            verify_double_task_recoverable(64, 3, 3, actual_task,
                                           expected_case.failed_name);
        }
    }

    check(cases[0].sum_task_times,
          "k=64 L0+L1 must report both task times and their sum");
    check(cases[1].sum_task_times,
          "k=64 L0+L2 must report both task times and their sum");
    check(!cases[2].sum_task_times,
          "k=64 G0+G1 must keep shared-task wall timing");
    check(cases[2].tasks.size() == 1,
          "k=64 G0+G1 must use one shared multi-output task");
    if (cases[2].tasks.size() == 1)
        check(cases[2].tasks[0].failed_block_ids == std::vector<int>({64, 65}),
              "k=64 G0+G1 must put G0 first so its owner is the compute proxy");
}

void verify_k64_benchmark_triple_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_k64_triple_block_cases();
    check(cases.size() == 1,
          "k=64 benchmark triple plan must contain exactly one case");
    if (cases.size() != 1)
        return;

    const auto &test_case = cases.front();
    check(test_case.failed_name == "G0+G1+G2",
          "k=64 triple case name mismatch");
    check(test_case.tasks.size() == 1,
          "k=64 G0+G1+G2 must use one shared multi-output task");
    if (test_case.tasks.size() != 1)
        return;

    const auto &task = test_case.tasks.front();
    check(task.failed_block_ids == std::vector<int>({64, 65, 66}),
          "k=64 triple failed IDs must be G0,G1,G2 in compute-owner order");
    check(task.source_block_ids == range(0, 64),
          "k=64 triple sources must be D0-D63 in order");
    std::vector<unsigned char> coefficients;
    check(ECProject::get_local_fill_plan(64, 3, 3, "AzureLRC",
                                         task.failed_block_ids,
                                         task.source_block_ids, coefficients),
          "k=64 G0+G1+G2 shared task is not recoverable");
    check(coefficients.size() == 3U * 64U,
          "k=64 triple recovery matrix must contain three output rows");
}

void verify_k96_benchmark_triple_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_triple_block_cases(96);
    check(cases.size() == 2, "k=96 triple plan must contain two cases");
    if (cases.size() != 2)
        return;

    check(cases[0].failed_name == "L0+L1+L2" && cases[0].tasks.size() == 3,
          "k=96 L0+L1+L2 case changed");
    if (cases[0].tasks.size() == 3) {
        const std::vector<int> failed_ids = {99, 100, 101};
        const std::vector<std::vector<int>> sources = {
            range(0, 24), range(24, 48), range(48, 72)};
        for (size_t i = 0; i < 3; ++i) {
            check(cases[0].tasks[i].failed_block_ids ==
                      std::vector<int>({failed_ids[i]}),
                  "k=96 local triple failed ID changed");
            check(cases[0].tasks[i].source_block_ids == sources[i],
                  "k=96 local triple sources changed");
            verify_double_task_recoverable(96, 3, 4, cases[0].tasks[i],
                                           "L0+L1+L2");
        }
    }

    check(cases[1].failed_name == "G0+G1+G2" && cases[1].tasks.size() == 1,
          "k=96 G0+G1+G2 case changed");
    if (cases[1].tasks.size() == 1) {
        const auto &task = cases[1].tasks[0];
        check(task.failed_block_ids == std::vector<int>({96, 97, 98}),
              "k=96 global triple failed IDs changed");
        check(task.source_block_ids == range(0, 96),
              "k=96 global triple sources changed");
        verify_double_task_recoverable(96, 3, 4, task, "G0+G1+G2");
    }
}

void verify_k128_benchmark_triple_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_triple_block_cases(128);
    check(cases.size() == 4, "k=128 triple plan must contain four cases");
    if (cases.size() != 4)
        return;

    const std::vector<std::string> names = {
        "L0+L1+L2", "L1+L2+L3", "L2+L3+L4"};
    const std::vector<std::vector<int>> failed = {
        {131, 132, 133}, {132, 133, 134}, {133, 134, 135}};
    const std::vector<std::vector<std::vector<int>>> sources = {
        {range(0, 25), range(25, 50), range(50, 76)},
        {range(25, 50), range(50, 76), range(76, 102)},
        {range(50, 76), range(76, 102), range(102, 128)}};
    for (size_t case_index = 0; case_index < names.size(); ++case_index) {
        check(cases[case_index].failed_name == names[case_index] &&
                  cases[case_index].tasks.size() == 3,
              "k=128 local triple case changed: " + names[case_index]);
        if (cases[case_index].tasks.size() != 3)
            continue;
        for (size_t task_index = 0; task_index < 3; ++task_index) {
            const auto &task = cases[case_index].tasks[task_index];
            check(task.failed_block_ids ==
                      std::vector<int>({failed[case_index][task_index]}),
                  "k=128 local triple failed ID changed");
            check(task.source_block_ids == sources[case_index][task_index],
                  "k=128 local triple sources changed");
            verify_double_task_recoverable(128, 3, 5, task, names[case_index]);
        }
    }

    check(cases[3].failed_name == "G0+G1+G2" && cases[3].tasks.size() == 1,
          "k=128 global triple case changed");
    if (cases[3].tasks.size() == 1) {
        const auto &task = cases[3].tasks[0];
        check(task.failed_block_ids == std::vector<int>({128, 129, 130}),
              "k=128 global triple failed IDs changed");
        check(task.source_block_ids == range(0, 128),
              "k=128 global triple sources changed");
        verify_double_task_recoverable(128, 3, 5, task, "G0+G1+G2");
    }
}

void verify_k64_benchmark_quadruple_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_k64_quadruple_block_cases();
    check(cases.size() == 1,
          "k=64 benchmark quadruple plan must contain exactly one case");
    if (cases.size() != 1)
        return;

    const auto &test_case = cases.front();
    check(test_case.failed_name == "G0+G1+G2+L0",
          "k=64 quadruple case name mismatch");
    check(test_case.tasks.size() == 1,
          "k=64 G0+G1+G2+L0 must use one shared multi-output task");
    if (test_case.tasks.size() != 1)
        return;

    const auto &task = test_case.tasks.front();
    check(task.failed_block_ids == std::vector<int>({64, 65, 66, 67}),
          "k=64 quadruple failed IDs must be G0,G1,G2,L0 in compute-owner order");
    check(task.source_block_ids == range(0, 64),
          "k=64 quadruple sources must be D0-D63 in order");
    std::vector<unsigned char> coefficients;
    check(ECProject::get_local_fill_plan(64, 3, 3, "AzureLRC",
                                         task.failed_block_ids,
                                         task.source_block_ids, coefficients),
          "k=64 G0+G1+G2+L0 shared task is not recoverable");
    check(coefficients.size() == 4U * 64U,
          "k=64 quadruple recovery matrix must contain four output rows");
}

void verify_k96_benchmark_quadruple_case()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_quadruple_block_cases(96);
    check(cases.size() == 1, "k=96 quadruple plan must contain one case");
    if (cases.size() != 1)
        return;

    const auto &test_case = cases.front();
    check(test_case.failed_name == "G0+G1+G2+L0",
          "k=96 quadruple case name changed");
    check(test_case.tasks.size() == 1,
          "k=96 quadruple case must use one shared task");
    if (test_case.tasks.size() != 1)
        return;

    const auto &task = test_case.tasks.front();
    check(task.failed_block_ids == std::vector<int>({96, 97, 98, 99}),
          "k=96 quadruple failed IDs changed");
    check(task.source_block_ids == range(0, 96),
          "k=96 quadruple sources changed");
    std::vector<unsigned char> coefficients;
    check(ECProject::get_local_fill_plan(96, 3, 4, "AzureLRC",
                                         task.failed_block_ids,
                                         task.source_block_ids, coefficients),
          "k=96 quadruple shared task is not recoverable");
    check(coefficients.size() == 4U * 96U,
          "k=96 quadruple recovery matrix must contain four output rows");
}

void verify_k128_benchmark_quadruple_cases()
{
    const auto cases = ECProject::RepairBenchmark::make_azure_quadruple_block_cases(128);
    check(cases.size() == 3, "k=128 quadruple plan must contain three cases");
    if (cases.size() != 3)
        return;

    const std::vector<std::string> names = {"L0+L1+L2+L3", "L1+L2+L3+L4"};
    const std::vector<std::vector<int>> failed = {
        {131, 132, 133, 134}, {132, 133, 134, 135}};
    const std::vector<std::vector<std::vector<int>>> sources = {
        {range(0, 25), range(25, 50), range(50, 76), range(76, 102)},
        {range(25, 50), range(50, 76), range(76, 102), range(102, 128)}};
    for (size_t case_index = 0; case_index < names.size(); ++case_index) {
        check(cases[case_index].failed_name == names[case_index] &&
                  cases[case_index].tasks.size() == 4,
              "k=128 local quadruple case changed: " + names[case_index]);
        if (cases[case_index].tasks.size() != 4)
            continue;
        for (size_t task_index = 0; task_index < 4; ++task_index) {
            const auto &task = cases[case_index].tasks[task_index];
            check(task.failed_block_ids ==
                      std::vector<int>({failed[case_index][task_index]}),
                  "k=128 local quadruple failed ID changed");
            check(task.source_block_ids == sources[case_index][task_index],
                  "k=128 local quadruple sources changed");
            verify_double_task_recoverable(128, 3, 5, task, names[case_index]);
        }
    }

    check(cases[2].failed_name == "G0+G1+G2+L0" && cases[2].tasks.size() == 1,
          "k=128 global quadruple case changed");
    if (cases[2].tasks.size() == 1) {
        const auto &task = cases[2].tasks[0];
        check(task.failed_block_ids == std::vector<int>({128, 129, 130, 131}),
              "k=128 global quadruple failed IDs changed");
        check(task.source_block_ids == range(0, 128),
              "k=128 global quadruple sources changed");
        verify_double_task_recoverable(128, 3, 5, task, "G0+G1+G2+L0");
    }
}

void verify_larger_azure_double_cases(int k, int r, int z)
{
    const auto cases = ECProject::RepairBenchmark::make_azure_double_block_cases(k);
    const size_t expected_count = k == 96 ? 2U : (k == 128 ? 4U : 1U);
    check(cases.size() == expected_count,
          "Azure k=" + std::to_string(k) + " double case count changed");
    if (cases.size() != expected_count)
        return;

    size_t global_index = 0;
    if (k == 96) {
        check(cases[0].failed_name == "L0+L1" && cases[0].tasks.size() == 2,
              "Azure k=96 L0+L1 case changed");
        if (cases[0].tasks.size() == 2) {
            check(cases[0].tasks[0].failed_block_ids == std::vector<int>({99}) &&
                      cases[0].tasks[0].source_block_ids == range(0, 24),
                  "Azure k=96 L0 task changed");
            check(cases[0].tasks[1].failed_block_ids == std::vector<int>({100}) &&
                      cases[0].tasks[1].source_block_ids == range(24, 48),
                  "Azure k=96 L1 task changed");
            verify_double_task_recoverable(k, r, z, cases[0].tasks[0], "L0+L1/L0");
            verify_double_task_recoverable(k, r, z, cases[0].tasks[1], "L0+L1/L1");
        }
        global_index = 1;
    } else if (k == 128) {
        const std::vector<std::string> names = {"L0+L1", "L0+L2", "L2+L3"};
        const std::vector<std::vector<int>> failed = {
            {131, 132}, {131, 133}, {133, 134}};
        const std::vector<std::vector<std::vector<int>>> sources = {
            {range(0, 25), range(25, 50)},
            {range(0, 25), range(50, 76)},
            {range(50, 76), range(76, 102)}};
        for (size_t case_index = 0; case_index < names.size(); ++case_index) {
            check(cases[case_index].failed_name == names[case_index] &&
                      cases[case_index].tasks.size() == 2,
                  "Azure k=128 local double case changed: " + names[case_index]);
            if (cases[case_index].tasks.size() != 2)
                continue;
            for (size_t task_index = 0; task_index < 2; ++task_index) {
                const auto &task = cases[case_index].tasks[task_index];
                check(task.failed_block_ids ==
                          std::vector<int>({failed[case_index][task_index]}),
                      "Azure k=128 local double failed ID changed");
                check(task.source_block_ids == sources[case_index][task_index],
                      "Azure k=128 local double sources changed");
                verify_double_task_recoverable(k, r, z, task, names[case_index]);
            }
        }
        global_index = 3;
    }

    check(cases[global_index].failed_name == "G0+G1",
          "Azure k=" + std::to_string(k) + " G0+G1 case name changed");
    check(cases[global_index].tasks.size() == 1,
          "Azure k=" + std::to_string(k) + " G0+G1 must remain one shared task");
    if (cases[global_index].tasks.size() != 1)
        return;
    check(cases[global_index].tasks[0].failed_block_ids == std::vector<int>({k, k + 1}),
          "Azure k=" + std::to_string(k) + " G0+G1 failed IDs changed");
    check(cases[global_index].tasks[0].source_block_ids == range(0, k),
          "Azure k=" + std::to_string(k) + " G0+G1 sources changed");
    verify_double_task_recoverable(k, r, z, cases[global_index].tasks[0], "G0+G1");
}

void verify_uneven_benchmark_coverage(int k, int r, int z)
{
    const auto cases = ECProject::RepairBenchmark::make_azure_uneven_single_block_cases(k, r, z);
    if (k == 96) {
        check(cases.size() == 2,
              "Azure k=96 single plan must contain exactly L0 and G0");
        if (cases.size() != 2)
            return;
        check(cases[0].failed_name == "L0" && cases[0].failed_block_id == 99 &&
                  cases[0].source_block_ids == range(0, 24),
              "Azure k=96 L0 single plan changed");
        check(cases[1].failed_name == "G0" && cases[1].failed_block_id == 96 &&
                  cases[1].source_block_ids == range(0, 96),
              "Azure k=96 G0 single plan changed");
        return;
    }
    check(cases.size() == static_cast<size_t>(z + 1),
          "benchmark plan must retain every local case and G0 for k=" + std::to_string(k));
    if (cases.size() != static_cast<size_t>(z + 1))
        return;
    for (int local = 0; local < z; ++local)
        check(cases[local].failed_name == "L" + std::to_string(local),
              "benchmark local case order changed for k=" + std::to_string(k));
    check(cases.back().failed_name == "G0" && cases.back().failed_block_id == k,
          "benchmark G0 case changed for k=" + std::to_string(k));
}

void verify_legacy_make_matrix(int k, int r, int z, const std::vector<int> &expected_sizes)
{
    std::vector<int> matrix(static_cast<size_t>(r + z) * k, 0);
    check(ECProject::lrc_make_matrix(k, r, z, matrix.data(), ECProject::Azure_LRC),
          "legacy lrc_make_matrix failed for k=" + std::to_string(k));

    const auto bounds = ECProject::get_azure_lrc_local_group_bounds(k, z);
    for (int group = 0; group < z; ++group) {
        check(bounds[group].second - bounds[group].first == expected_sizes[group],
              "legacy matrix group size mismatch for k=" + std::to_string(k));
        for (int data = 0; data < k; ++data) {
            const bool covered = data >= bounds[group].first && data < bounds[group].second;
            check(matrix[static_cast<size_t>(r + group) * k + data] == (covered ? 1 : 0),
                  "legacy Azure local row coverage mismatch for k=" + std::to_string(k));
        }
    }

    std::fill(matrix.begin(), matrix.end(), 0);
    check(ECProject::lrc_make_matrix(k, r, z, matrix.data(), ECProject::Optimal_Cauchy_LRC),
          "Optimal Cauchy lrc_make_matrix failed for k=" + std::to_string(k));
    std::vector<unsigned char> optimal_matrix(static_cast<size_t>(k + r + z) * k);
    ECProject::gen_optimal_lrc_matrix(optimal_matrix.data(), k, r, z);
    for (int parity = 0; parity < r + z; ++parity) {
        for (int data = 0; data < k; ++data) {
            check(matrix[static_cast<size_t>(parity) * k + data] ==
                      optimal_matrix[static_cast<size_t>(k + parity) * k + data],
                  "Optimal Cauchy legacy/main matrix mismatch for k=" + std::to_string(k));
        }
    }
}

std::unordered_map<int, std::vector<int>> legacy_layout(int k, int r, int z)
{
    std::unordered_map<int, std::vector<int>> result;
    const int local_size = k / z;
    const int groups_per_local = local_size / (r + 1) + 1;
    const int slots = local_size + 1;
    const int base = slots / groups_per_local;
    const int extra = slots % groups_per_local;
    int data = 0;
    int group = 0;
    for (int local = 0; local < z; ++local) {
        for (int part = 0; part < groups_per_local; ++part) {
            const int part_slots = base + (part < extra ? 1 : 0);
            const bool last = part == groups_per_local - 1;
            for (int i = 0; i < part_slots - (last ? 1 : 0); ++i)
                result[group].push_back(data++);
            if (last)
                result[group].push_back(k + r + local);
            ++group;
        }
    }
    for (int global = 0; global < r; ++global)
        result[group].push_back(k + global);
    return result;
}

void verify_legacy_layouts()
{
    const std::vector<std::tuple<int, int, int>> cases = {
        {24, 2, 2}, {48, 3, 4}, {72, 4, 4}};
    for (const auto &[k, r, z] : cases)
        check(ECProject::get_azurelrc_group_id_to_block_ids(k, r, z) == legacy_layout(k, r, z),
              "legacy Azure placement changed for k=" + std::to_string(k));
}

} // namespace

int main()
{
    verify_alrc_plus();
    const auto k96_bounds = ECProject::get_azure_lrc_local_group_bounds(96, 4);
    check(ECProject::get_azure_lrc_local_group_sizes(96, 4) ==
              std::vector<int>({24, 24, 24, 24}),
          "k=96 local group sizes must be [24,24,24,24]");
    check(k96_bounds == std::vector<std::pair<int, int>>({
                            {0, 24}, {24, 48}, {48, 72}, {72, 96}}),
          "k=96 local group bounds must cover four consecutive 24-block ranges");
    verify_new_case(96, 3, 4, {24, 24, 24, 24});
    verify_new_case(64, 3, 3, {21, 21, 22});
    verify_new_case(128, 3, 5, {25, 25, 26, 26, 26});
    verify_benchmark_failure_types();
    verify_k64_benchmark_single_cases();
    verify_k64_benchmark_double_cases();
    verify_k64_benchmark_triple_cases();
    verify_k96_benchmark_triple_cases();
    verify_k128_benchmark_triple_cases();
    verify_k64_benchmark_quadruple_cases();
    verify_k96_benchmark_quadruple_case();
    verify_k128_benchmark_quadruple_cases();
    verify_larger_azure_double_cases(96, 3, 4);
    verify_larger_azure_double_cases(128, 3, 5);
    verify_uneven_benchmark_coverage(96, 3, 4);
    verify_uneven_benchmark_coverage(128, 3, 5);
    verify_legacy_make_matrix(96, 3, 4, {24, 24, 24, 24});
    verify_legacy_make_matrix(64, 3, 3, {21, 21, 22});
    verify_legacy_make_matrix(128, 3, 5, {25, 25, 26, 26, 26});
    verify_legacy_layouts();
    if (failures == 0)
        std::cout << "Azure uneven-group verification passed\n";
    return failures == 0 ? 0 : 1;
}
