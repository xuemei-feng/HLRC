#include "encoder.h"
#include <algorithm>
#include <iostream>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <tuple>
#include <unordered_set>
#include <vector>

using namespace ECProject;
namespace {
void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct ExpectedPlan {
  std::vector<int> sources;
  std::vector<unsigned char> coefficients;
  int group_id = -1;
  int parity_block_id = -1;
};

std::optional<ExpectedPlan>
enumerate_original_equations(int k, int r, int z, int failed,
                             const std::vector<int> &unavailable) {
  const auto groups = get_olrc_local_group_block_ids(k, r, z);
  const std::unordered_set<int> unavailable_set(unavailable.begin(),
                                                unavailable.end());
  ExpectedPlan best;
  bool found = false;
  for (size_t group_id = 0; group_id < groups.size(); ++group_id) {
    const auto &group = groups[group_id];
    if (std::find(group.begin(), group.end(), failed) == group.end())
      continue;
    for (int parity : group) {
      if (parity < k + r)
        continue;
      std::vector<int> candidate;
      for (int block : group)
        if (block != failed && (block < k + r || block == parity))
          candidate.push_back(block);
      std::vector<unsigned char> candidate_coefficients;
      if (!get_local_fill_plan(k, r, z, "OLRC", {failed}, candidate,
                               candidate_coefficients))
        continue;
      std::vector<int> sources;
      for (size_t i = 0; i < candidate.size(); ++i)
        if (candidate_coefficients[i] != 0)
          sources.push_back(candidate[i]);
      if (sources.empty() ||
          std::any_of(sources.begin(), sources.end(),
                      [&unavailable_set](int source) {
                        return unavailable_set.count(source) != 0;
                      }))
        continue;
      std::vector<unsigned char> coefficients;
      require(
          get_local_fill_plan(k, r, z, "OLRC", {failed}, sources, coefficients),
          "pruned original equation cannot recover failure");
      require(std::none_of(coefficients.begin(), coefficients.end(),
                           [](unsigned char value) { return value == 0; }),
              "pruned original equation retained a zero coefficient");
      const auto key = std::tie(group_id, parity, sources);
      const auto best_key =
          std::tie(best.group_id, best.parity_block_id, best.sources);
      if (!found || sources.size() < best.sources.size() ||
          (sources.size() == best.sources.size() && key < best_key)) {
        found = true;
        best.sources = std::move(sources);
        best.coefficients = std::move(coefficients);
        best.group_id = static_cast<int>(group_id);
        best.parity_block_id = parity;
      }
    }
  }
  if (!found)
    return std::nullopt;
  return best;
}

void verify(int k, int r, int z, int failed) {
  const std::optional<ExpectedPlan> expected =
      enumerate_original_equations(k, r, z, failed, {failed});
  require(expected.has_value(),
          "failed-only case has no original recovery equation");
  SingleBlockRecoveryPlan first, second;
  require(get_min_single_block_recovery_plan(k, r, z, "OLRC", failed, {failed},
                                             first),
          "planning failed");
  require(get_min_single_block_recovery_plan(k, r, z, "OLRC", failed, {failed},
                                             second),
          "repeat failed");
  require(first.exact_within_original_equations,
          "missing original-equation scope marker");
  require(first.source_block_ids == expected->sources &&
              first.coefficients == expected->coefficients &&
              first.logical_group_id == expected->group_id &&
              first.selected_parity_block_id == expected->parity_block_id,
          "planner did not select the independently enumerated minimum "
          "original equation");
  require(first.source_block_ids == second.source_block_ids &&
              first.coefficients == second.coefficients &&
              first.logical_group_id == second.logical_group_id &&
              first.selected_parity_block_id == second.selected_parity_block_id,
          "nondeterministic plan");
  require(!first.source_block_ids.empty() &&
              first.source_block_ids.size() == first.coefficients.size(),
          "invalid shape");
  std::set<int> unique(first.source_block_ids.begin(),
                       first.source_block_ids.end());
  require(unique.size() == first.source_block_ids.size() &&
              !unique.count(failed),
          "invalid sources");

  const auto groups = get_olrc_local_group_block_ids(k, r, z);
  require(first.logical_group_id >= 0 &&
              first.logical_group_id < static_cast<int>(groups.size()),
          "group id invalid");
  const auto &group = groups[static_cast<size_t>(first.logical_group_id)];
  require(first.selected_parity_block_id >= k + r &&
              std::find(group.begin(), group.end(),
                        first.selected_parity_block_id) != group.end(),
          "selected parity is not an original parity in the selected group");
  for (int source : first.source_block_ids) {
    require(std::find(group.begin(), group.end(), source) != group.end(),
            "source outside selected group");
    require(source < k + r || source == first.selected_parity_block_id,
            "plan uses another parity and therefore a combined equation");
  }

  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_olrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t i = 0; i < first.source_block_ids.size(); ++i)
      value ^=
          gf_mul(first.coefficients[i],
                 generator[static_cast<size_t>(first.source_block_ids[i]) * k +
                           column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "generator identity failed");
  }
}

std::optional<ExpectedPlan>
enumerate_alrc_original_equations(int k, int r, int z, int failed,
                                  const std::vector<int> &unavailable) {
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_alrc_matrix(generator.data(), k, r, z);
  const std::unordered_set<int> unavailable_set(unavailable.begin(),
                                                unavailable.end());
  if (failed >= k && failed < k + r) {
    ExpectedPlan plan;
    plan.parity_block_id = failed;
    for (int data = 0; data < k; ++data) {
      const unsigned char coefficient =
          generator[static_cast<size_t>(failed) * k + data];
      if (coefficient != 0) {
        if (unavailable_set.count(data))
          return std::nullopt;
        plan.sources.push_back(data);
        plan.coefficients.push_back(coefficient);
      }
    }
    return plan.sources.empty() ? std::nullopt
                                : std::optional<ExpectedPlan>(std::move(plan));
  }

  const auto groups = get_alrc_local_group_block_ids(k, r, z);
  ExpectedPlan best;
  bool found = false;
  for (size_t group_id = 0; group_id < groups.size(); ++group_id) {
    const auto &group = groups[group_id];
    if (std::find(group.begin(), group.end(), failed) == group.end())
      continue;
    for (int parity : group) {
      if (parity < k + r || (failed >= k + r && parity != failed))
        continue;
      ExpectedPlan candidate;
      candidate.group_id = static_cast<int>(group_id);
      candidate.parity_block_id = parity;
      const unsigned char failed_coefficient =
          failed < k ? generator[static_cast<size_t>(parity) * k + failed] : 1;
      if (failed_coefficient == 0)
        continue;
      const unsigned char inverse = gf_inv(failed_coefficient);
      for (int data = 0; data < k; ++data) {
        const unsigned char row_coefficient =
            generator[static_cast<size_t>(parity) * k + data];
        if (row_coefficient == 0 || data == failed)
          continue;
        candidate.sources.push_back(data);
        candidate.coefficients.push_back(
            failed < k ? gf_mul(inverse, row_coefficient) : row_coefficient);
      }
      if (failed < k) {
        candidate.sources.push_back(parity);
        candidate.coefficients.push_back(inverse);
      }
      if (candidate.sources.empty() ||
          std::any_of(candidate.sources.begin(), candidate.sources.end(),
                      [&unavailable_set](int source) {
                        return unavailable_set.count(source) != 0;
                      }))
        continue;
      if (!found || candidate.sources.size() < best.sources.size() ||
          (candidate.sources.size() == best.sources.size() &&
           std::tie(candidate.parity_block_id, candidate.sources) <
               std::tie(best.parity_block_id, best.sources))) {
        found = true;
        best = std::move(candidate);
      }
    }
  }
  return found ? std::optional<ExpectedPlan>(std::move(best)) : std::nullopt;
}

void verify_alrc(int k, int r, int z, int failed) {
  const auto expected =
      enumerate_alrc_original_equations(k, r, z, failed, {failed});
  require(expected.has_value(), "ALRC oracle found no original equation");
  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(k, r, z, "ALRC", failed, {failed},
                                             plan),
          "ALRC planning failed");
  require(plan.source_block_ids == expected->sources &&
              plan.coefficients == expected->coefficients &&
              plan.logical_group_id == expected->group_id &&
              plan.selected_parity_block_id == expected->parity_block_id,
          "ALRC plan differs from original-row oracle");
  require(plan.exact_within_original_equations,
          "ALRC plan missing exact marker");
  require(plan.source_block_ids.size() == plan.coefficients.size() &&
              std::none_of(plan.coefficients.begin(), plan.coefficients.end(),
                           [](unsigned char value) { return value == 0; }) &&
              std::find(plan.source_block_ids.begin(),
                        plan.source_block_ids.end(),
                        failed) == plan.source_block_ids.end(),
          "ALRC plan shape is invalid");

  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_alrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t i = 0; i < plan.source_block_ids.size(); ++i)
      value ^=
          gf_mul(plan.coefficients[i],
                 generator[static_cast<size_t>(plan.source_block_ids[i]) * k +
                           column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "ALRC generator identity failed");
  }
}

bool solve_nlrc_coefficients(const std::vector<unsigned char> &generator, int k,
                             int failed, const std::vector<int> &sources,
                             std::vector<unsigned char> &coefficients) {
  const int source_count = static_cast<int>(sources.size());
  std::vector<unsigned char> matrix(static_cast<size_t>(k) * source_count);
  std::vector<unsigned char> target(k);
  for (int row = 0; row < k; ++row) {
    for (int column = 0; column < source_count; ++column)
      matrix[static_cast<size_t>(row) * source_count + column] =
          generator[static_cast<size_t>(sources[column]) * k + row];
    target[row] = generator[static_cast<size_t>(failed) * k + row];
  }
  int pivot_row = 0;
  std::vector<int> pivot_columns;
  for (int column = 0; column < source_count && pivot_row < k; ++column) {
    int selected = pivot_row;
    while (selected < k &&
           matrix[static_cast<size_t>(selected) * source_count + column] == 0)
      ++selected;
    if (selected == k)
      continue;
    for (int c = 0; c < source_count; ++c)
      std::swap(matrix[static_cast<size_t>(pivot_row) * source_count + c],
                matrix[static_cast<size_t>(selected) * source_count + c]);
    std::swap(target[pivot_row], target[selected]);
    const unsigned char inverse =
        gf_inv(matrix[static_cast<size_t>(pivot_row) * source_count + column]);
    for (int c = 0; c < source_count; ++c)
      matrix[static_cast<size_t>(pivot_row) * source_count + c] = gf_mul(
          matrix[static_cast<size_t>(pivot_row) * source_count + c], inverse);
    target[pivot_row] = gf_mul(target[pivot_row], inverse);
    for (int row = 0; row < k; ++row) {
      if (row == pivot_row)
        continue;
      const unsigned char factor =
          matrix[static_cast<size_t>(row) * source_count + column];
      for (int c = 0; c < source_count; ++c)
        matrix[static_cast<size_t>(row) * source_count + c] ^= gf_mul(
            factor, matrix[static_cast<size_t>(pivot_row) * source_count + c]);
      target[row] ^= gf_mul(factor, target[pivot_row]);
    }
    pivot_columns.push_back(column);
    ++pivot_row;
  }
  for (int row = 0; row < k; ++row) {
    const bool zero = std::all_of(
        matrix.begin() + static_cast<size_t>(row) * source_count,
        matrix.begin() + static_cast<size_t>(row + 1) * source_count,
        [](unsigned char value) { return value == 0; });
    if (zero && target[row] != 0)
      return false;
  }
  coefficients.assign(sources.size(), 0);
  for (size_t row = 0; row < pivot_columns.size(); ++row)
    coefficients[static_cast<size_t>(pivot_columns[row])] = target[row];
  return true;
}

std::optional<ExpectedPlan>
enumerate_nlrc_original_rows(int k, int r, int z, int failed,
                             const std::vector<int> &unavailable) {
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_nlrc_matrix(generator.data(), k, r, z);
  const auto groups = get_nlrc_local_group_block_ids(k, r, z);
  const std::unordered_set<int> unavailable_set(unavailable.begin(),
                                                unavailable.end());
  ExpectedPlan best;
  bool found = false;
  for (size_t group_id = 0; group_id < groups.size(); ++group_id) {
    const auto &group = groups[group_id];
    if (std::find(group.begin(), group.end(), failed) == group.end())
      continue;
    for (int parity : group) {
      if (parity < k + r)
        continue;
      std::vector<int> equation_members;
      for (int member : group)
        if (member != failed && (member < k + r || member == parity))
          equation_members.push_back(member);
      std::vector<unsigned char> equation_coefficients;
      if (!solve_nlrc_coefficients(generator, k, failed, equation_members,
                                   equation_coefficients))
        continue;
      ExpectedPlan candidate;
      candidate.group_id = static_cast<int>(group_id);
      candidate.parity_block_id = parity;
      for (size_t i = 0; i < equation_members.size(); ++i)
        if (equation_coefficients[i] != 0) {
          candidate.sources.push_back(equation_members[i]);
          candidate.coefficients.push_back(equation_coefficients[i]);
        }
      if (candidate.sources.empty() ||
          std::any_of(candidate.sources.begin(), candidate.sources.end(),
                      [&unavailable_set](int source) {
                        return unavailable_set.count(source) != 0;
                      }))
        continue;
      std::vector<unsigned char> checked;
      require(solve_nlrc_coefficients(generator, k, failed, candidate.sources,
                                      checked) &&
                  checked == candidate.coefficients,
              "NLRC oracle pruning changed the original row identity");
      const auto key = std::tie(candidate.group_id, candidate.parity_block_id,
                                candidate.sources);
      const auto best_key =
          std::tie(best.group_id, best.parity_block_id, best.sources);
      if (!found || candidate.sources.size() < best.sources.size() ||
          (candidate.sources.size() == best.sources.size() && key < best_key)) {
        found = true;
        best = std::move(candidate);
      }
    }
  }
  return found ? std::optional<ExpectedPlan>(std::move(best)) : std::nullopt;
}

void verify_nlrc_case(int k, int r, int z, int failed,
                      const std::vector<int> &unavailable) {
  const auto expected =
      enumerate_nlrc_original_rows(k, r, z, failed, unavailable);
  SingleBlockRecoveryPlan plan;
  const bool found = get_min_single_block_recovery_plan(k, r, z, "NLRC", failed,
                                                        unavailable, plan);
  require(found == expected.has_value(), "NLRC planner differs from oracle");
  if (!found) {
    require(plan.source_block_ids.empty() && plan.coefficients.empty() &&
                plan.logical_group_id == -1 &&
                plan.selected_parity_block_id == -1 &&
                !plan.exact_within_original_equations,
            "NLRC failed plan retained partial state");
    return;
  }
  require(plan.source_block_ids == expected->sources &&
              plan.coefficients == expected->coefficients &&
              plan.logical_group_id == expected->group_id &&
              plan.selected_parity_block_id == expected->parity_block_id &&
              plan.exact_within_original_equations,
          "NLRC plan does not match original-row oracle");
  const auto groups = get_nlrc_local_group_block_ids(k, r, z);
  const auto &group = groups[static_cast<size_t>(plan.logical_group_id)];
  for (int source : plan.source_block_ids)
    require(std::find(group.begin(), group.end(), source) != group.end(),
            "NLRC source is outside the logical group");
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_nlrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t i = 0; i < plan.source_block_ids.size(); ++i)
      value ^=
          gf_mul(plan.coefficients[i],
                 generator[static_cast<size_t>(plan.source_block_ids[i]) * k +
                           column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "NLRC generator identity failed");
  }
}

void verify_nlrc() {
  for (const auto parameters :
       {std::tuple{64, 3, 5}, std::tuple{96, 3, 7}, std::tuple{128, 3, 9}}) {
    const auto [k, r, z] = parameters;
    for (int failed = 0; failed < k + r + z; ++failed)
      verify_nlrc_case(k, r, z, failed, {failed});
  }
  for (int failed : {96, 97, 98}) {
    SingleBlockRecoveryPlan plan;
    require(get_min_single_block_recovery_plan(96, 3, 7, "NLRC", failed,
                                               {failed}, plan),
            "NLRC k96 global planning failed");
    require(plan.logical_group_id == 3 && plan.selected_parity_block_id == 105,
            "NLRC k96 global did not select the tail local row");
    for (int source : plan.source_block_ids)
      require(((source >= 74 && source <= 98) || source == 105) &&
                  source != failed,
              "NLRC k96 global source expanded outside tail logical members");
  }
  for (int failed : {0, 99, 74, 96, 105}) {
    const auto available =
        enumerate_nlrc_original_rows(96, 3, 7, failed, {failed});
    require(available.has_value(), "NLRC unavailable setup failed");
    verify_nlrc_case(96, 3, 7, failed, {failed, available->sources.front()});
  }
}

ExpectedPlan azure_original_row_oracle(int k, int r, int z, int failed) {
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_azure_lrc_matrix(generator.data(), k, r, z);
  ExpectedPlan expected;
  expected.parity_block_id = failed;
  if (failed < k) {
    const auto bounds = get_azure_lrc_local_group_bounds(k, z);
    for (int group = 0; group < z; ++group)
      if (failed >= bounds[group].first && failed < bounds[group].second) {
        expected.group_id = group;
        expected.parity_block_id = k + r + group;
        break;
      }
    require(expected.group_id >= 0, "Azure oracle did not find local group");
    const size_t row = static_cast<size_t>(expected.parity_block_id) * k;
    for (int data = 0; data < k; ++data)
      if (data != failed && generator[row + data] != 0) {
        expected.sources.push_back(data);
        expected.coefficients.push_back(1);
      }
    expected.sources.push_back(expected.parity_block_id);
    expected.coefficients.push_back(1);
  } else {
    if (failed >= k + r)
      expected.group_id = failed - k - r;
    const size_t row = static_cast<size_t>(failed) * k;
    for (int data = 0; data < k; ++data)
      if (generator[row + data] != 0) {
        expected.sources.push_back(data);
        expected.coefficients.push_back(generator[row + data]);
      }
  }
  return expected;
}

void verify_azure_case(int k, int r, int z, int failed) {
  const ExpectedPlan expected = azure_original_row_oracle(k, r, z, failed);
  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(k, r, z, "AzureLRC", failed,
                                             {failed}, plan),
          "Azure planning failed");
  require(plan.source_block_ids == expected.sources &&
              plan.coefficients == expected.coefficients &&
              plan.logical_group_id == expected.group_id &&
              plan.selected_parity_block_id == expected.parity_block_id &&
              plan.exact_within_original_equations,
          "Azure plan differs from original-row oracle");
  require(std::none_of(plan.coefficients.begin(), plan.coefficients.end(),
                       [](unsigned char value) { return value == 0; }),
          "Azure plan contains zero coefficient");
  std::vector<unsigned char> checked;
  require(get_local_fill_plan(k, r, z, "AzureLRC", {failed},
                              plan.source_block_ids, checked) &&
              checked == plan.coefficients,
          "Azure local fill verification failed");
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_azure_lrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t i = 0; i < plan.source_block_ids.size(); ++i)
      value ^=
          gf_mul(plan.coefficients[i],
                 generator[static_cast<size_t>(plan.source_block_ids[i]) * k +
                           column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "Azure generator identity failed");
  }
}

void verify_azure() {
  for (const auto parameters :
       {std::tuple{64, 3, 3}, std::tuple{96, 3, 4}, std::tuple{128, 3, 5}}) {
    const auto [k, r, z] = parameters;
    for (int failed = 0; failed < k + r + z; ++failed)
      verify_azure_case(k, r, z, failed);
    for (int failed : {0, k, k + r}) {
      const ExpectedPlan expected = azure_original_row_oracle(k, r, z, failed);
      SingleBlockRecoveryPlan plan;
      require(!get_min_single_block_recovery_plan(
                  k, r, z, "AzureLRC", failed,
                  {failed, expected.sources.front()}, plan),
              "Azure accepted an unavailable required source");
      require(plan.source_block_ids.empty() && plan.coefficients.empty() &&
                  plan.logical_group_id == -1 &&
                  plan.selected_parity_block_id == -1 &&
                  !plan.exact_within_original_equations,
              "Azure unavailable failure retained partial plan");
    }
  }
  SingleBlockRecoveryPlan plan;
  require(
      get_min_single_block_recovery_plan(96, 3, 4, "AzureLRC", 0, {0}, plan),
      "Azure k96 data 0 planning failed");
  std::vector<int> data_sources;
  for (int source = 1; source < 24; ++source)
    data_sources.push_back(source);
  data_sources.push_back(99);
  require(plan.source_block_ids == data_sources && plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "Azure k96 data 0 plan mismatch");
  require(get_min_single_block_recovery_plan(96, 3, 4, "AzureLRC", 99, {99},
                                             plan) &&
              plan.source_block_ids ==
                  std::vector<int>({0,  1,  2,  3,  4,  5,  6,  7,
                                    8,  9,  10, 11, 12, 13, 14, 15,
                                    16, 17, 18, 19, 20, 21, 22, 23}),
          "Azure k96 local 99 plan mismatch");
  require(
      get_min_single_block_recovery_plan(96, 3, 4, "AzureLRC", 96, {96}, plan),
      "Azure k96 global 96 planning failed");
  std::vector<int> global_sources(96);
  std::iota(global_sources.begin(), global_sources.end(), 0);
  require(plan.source_block_ids == global_sources &&
              plan.logical_group_id == -1 &&
              plan.selected_parity_block_id == 96,
          "Azure k96 global 96 plan mismatch");
}

std::optional<ExpectedPlan>
optimal_original_row_oracle(int k, int r, int z, int failed,
                            const std::vector<int> &unavailable) {
  const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
  const std::unordered_set<int> blocked(unavailable.begin(), unavailable.end());
  std::vector<int> groups;
  if (failed < k) {
    for (int group = 0; group < z; ++group)
      if (failed >= bounds[group].first && failed < bounds[group].second) {
        groups.push_back(group);
        break;
      }
  } else if (failed >= k + r) {
    groups.push_back(failed - k - r);
  } else {
    groups.resize(z);
    std::iota(groups.begin(), groups.end(), 0);
  }

  ExpectedPlan best;
  bool found = false;
  for (int group : groups) {
    ExpectedPlan candidate;
    candidate.group_id = group;
    candidate.parity_block_id = k + r + group;
    for (int data = bounds[group].first; data < bounds[group].second; ++data)
      if (data != failed)
        candidate.sources.push_back(data);
    for (int global = k; global < k + r; ++global)
      if (global != failed)
        candidate.sources.push_back(global);
    if (candidate.parity_block_id != failed)
      candidate.sources.push_back(candidate.parity_block_id);
    if (std::any_of(candidate.sources.begin(), candidate.sources.end(),
                    [&blocked](int source) { return blocked.count(source); }))
      continue;
    if (!found || candidate.sources.size() < best.sources.size() ||
        (candidate.sources.size() == best.sources.size() &&
         candidate.group_id < best.group_id)) {
      found = true;
      best = std::move(candidate);
    }
  }
  return found ? std::optional<ExpectedPlan>(std::move(best)) : std::nullopt;
}

void verify_optimal_case(int k, int r, int z, int failed) {
  const auto expected = optimal_original_row_oracle(k, r, z, failed, {failed});
  require(expected.has_value(), "OptimalLRC oracle found no original row");
  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(k, r, z, "OptimalLRC", failed,
                                             {failed}, plan),
          "OptimalLRC planning failed");
  require(plan.source_block_ids == expected->sources &&
              plan.logical_group_id == expected->group_id &&
              plan.selected_parity_block_id == expected->parity_block_id &&
              plan.exact_within_original_equations,
          "OptimalLRC plan differs from original-row oracle");
  require(plan.coefficients.size() == plan.source_block_ids.size() &&
              std::none_of(plan.coefficients.begin(), plan.coefficients.end(),
                           [](unsigned char value) { return value == 0; }),
          "OptimalLRC coefficients are invalid");
  std::vector<unsigned char> solved;
  require(get_local_fill_plan(k, r, z, "OptimalLRC", {failed},
                              plan.source_block_ids, solved) &&
              solved == plan.coefficients,
          "OptimalLRC coefficients differ from local fill plan");
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_optimal_lrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t index = 0; index < plan.source_block_ids.size(); ++index)
      value ^= gf_mul(
          plan.coefficients[index],
          generator[static_cast<size_t>(plan.source_block_ids[index]) * k +
                    column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "OptimalLRC generator identity failed");
  }
}

void require_empty_plan(const SingleBlockRecoveryPlan &plan,
                        const char *message) {
  require(plan.source_block_ids.empty() && plan.coefficients.empty() &&
              plan.logical_group_id == -1 &&
              plan.selected_parity_block_id == -1 &&
              !plan.exact_within_original_equations,
          message);
}

void verify_optimal() {
  for (const auto &parameters :
       {std::tuple{64, 3, 3}, std::tuple{96, 3, 4},
        std::tuple{128, 3, 5}}) {
    const auto [k, r, z] = parameters;
    for (int failed = 0; failed < k + r + z; ++failed)
      verify_optimal_case(k, r, z, failed);

    for (int failed : {0, k + r}) {
      const auto expected =
          optimal_original_row_oracle(k, r, z, failed, {failed});
      require(expected.has_value(), "OptimalLRC unavailable setup failed");
      SingleBlockRecoveryPlan plan;
      require(!get_min_single_block_recovery_plan(
                  k, r, z, "OptimalLRC", failed,
                  {failed, expected->sources.front()}, plan),
              "OptimalLRC unique row accepted unavailable source");
      require_empty_plan(plan,
                         "OptimalLRC unique-row failure retained partial plan");
    }

    const int failed_global = k;
    const auto first =
        optimal_original_row_oracle(k, r, z, failed_global, {failed_global});
    require(first.has_value() && first->group_id == 0,
            "OptimalLRC minimum global group is not group zero");
    const int blocked_first = first->sources.front();
    const auto next = optimal_original_row_oracle(
        k, r, z, failed_global, {failed_global, blocked_first});
    require(next.has_value() && next->group_id != 0,
            "OptimalLRC oracle did not select the next original row");
    SingleBlockRecoveryPlan plan;
    require(get_min_single_block_recovery_plan(
                k, r, z, "OptimalLRC", failed_global,
                {failed_global, blocked_first}, plan) &&
                plan.source_block_ids == next->sources &&
                plan.logical_group_id == next->group_id &&
                plan.selected_parity_block_id == next->parity_block_id,
            "OptimalLRC did not skip a blocked global candidate");

    std::vector<int> all_blocked{failed_global};
    const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
    for (const auto &bound : bounds)
      all_blocked.push_back(bound.first);
    require(!get_min_single_block_recovery_plan(
                k, r, z, "OptimalLRC", failed_global, all_blocked, plan),
            "OptimalLRC accepted globally blocked original rows");
    require_empty_plan(plan,
                       "OptimalLRC global failure retained partial plan");
  }

  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(96, 3, 4, "OptimalLRC", 0, {0},
                                             plan),
          "OptimalLRC k96 D0 planning failed");
  std::vector<int> expected_data;
  for (int block = 1; block < 24; ++block)
    expected_data.push_back(block);
  expected_data.insert(expected_data.end(), {96, 97, 98, 99});
  require(plan.source_block_ids == expected_data && plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "OptimalLRC k96 D0 sources mismatch");

  require(get_min_single_block_recovery_plan(96, 3, 4, "OptimalLRC", 99,
                                             {99}, plan),
          "OptimalLRC k96 L99 planning failed");
  std::vector<int> expected_local(24);
  std::iota(expected_local.begin(), expected_local.end(), 0);
  expected_local.insert(expected_local.end(), {96, 97, 98});
  require(plan.source_block_ids == expected_local && plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "OptimalLRC k96 L99 sources mismatch");

  require(get_min_single_block_recovery_plan(96, 3, 4, "OptimalLRC", 96,
                                             {96}, plan),
          "OptimalLRC k96 G96 planning failed");
  std::vector<int> expected_global(24);
  std::iota(expected_global.begin(), expected_global.end(), 0);
  expected_global.insert(expected_global.end(), {97, 98, 99});
  require(plan.source_block_ids == expected_global &&
              plan.source_block_ids.size() == 27 &&
              plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "OptimalLRC k96 G96 sources mismatch");
}

ExpectedPlan uniform_original_row_oracle(int k, int r, int z, int failed) {
  const auto bounds = get_uniform_lrc_data_like_group_bounds(k, r, z);
  ExpectedPlan expected;
  if (failed < k + r) {
    for (int group = 0; group < z; ++group)
      if (failed >= bounds[group].first && failed < bounds[group].second) {
        expected.group_id = group;
        break;
      }
  } else {
    expected.group_id = failed - k - r;
  }
  require(expected.group_id >= 0 && expected.group_id < z,
          "UniformLRC oracle did not find original local row");
  expected.parity_block_id = k + r + expected.group_id;
  for (int block = bounds[expected.group_id].first;
       block < bounds[expected.group_id].second; ++block)
    if (block != failed)
      expected.sources.push_back(block);
  if (failed != expected.parity_block_id)
    expected.sources.push_back(expected.parity_block_id);
  return expected;
}

void verify_uniform_case(int k, int r, int z, int failed) {
  const ExpectedPlan expected = uniform_original_row_oracle(k, r, z, failed);
  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(k, r, z, "UniformLRC", failed,
                                             {failed}, plan),
          "UniformLRC planning failed");
  require(plan.source_block_ids == expected.sources &&
              plan.logical_group_id == expected.group_id &&
              plan.selected_parity_block_id == expected.parity_block_id &&
              plan.exact_within_original_equations,
          "UniformLRC plan differs from independent original-row oracle");
  require(plan.coefficients.size() == plan.source_block_ids.size() &&
              std::none_of(plan.coefficients.begin(), plan.coefficients.end(),
                           [](unsigned char value) { return value == 0; }),
          "UniformLRC coefficients are invalid");
  std::vector<unsigned char> solved;
  require(get_local_fill_plan(k, r, z, "UniformLRC", {failed},
                              plan.source_block_ids, solved) &&
              solved == plan.coefficients,
          "UniformLRC coefficients differ from local fill plan");

  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_uniform_lrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t index = 0; index < plan.source_block_ids.size(); ++index)
      value ^= gf_mul(
          plan.coefficients[index],
          generator[static_cast<size_t>(plan.source_block_ids[index]) * k +
                    column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "UniformLRC generator identity failed");
  }
}

void verify_uniform() {
  for (const auto &parameters :
       {std::tuple{64, 3, 3}, std::tuple{96, 3, 4},
        std::tuple{128, 3, 5}}) {
    const auto [k, r, z] = parameters;
    for (int failed = 0; failed < k + r + z; ++failed)
      verify_uniform_case(k, r, z, failed);
    for (int failed : {0, k, k + r}) {
      const ExpectedPlan expected = uniform_original_row_oracle(k, r, z, failed);
      SingleBlockRecoveryPlan plan;
      require(!get_min_single_block_recovery_plan(
                  k, r, z, "UniformLRC", failed,
                  {failed, expected.sources.front()}, plan),
              "UniformLRC accepted an unavailable required source");
      require_empty_plan(
          plan, "UniformLRC unavailable failure retained partial plan");
    }
  }

  const auto bounds = get_uniform_lrc_data_like_group_bounds(96, 3, 4);
  require(bounds == std::vector<std::pair<int, int>>(
                        {{0, 24}, {24, 49}, {49, 74}, {74, 99}}),
          "UniformLRC k96 uneven bounds mismatch");

  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(96, 3, 4, "UniformLRC", 0, {0},
                                             plan),
          "UniformLRC k96 D0 planning failed");
  std::vector<int> d0_sources;
  for (int block = 1; block < 24; ++block)
    d0_sources.push_back(block);
  d0_sources.push_back(99);
  require(plan.source_block_ids == d0_sources && plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "UniformLRC k96 D0 sources mismatch");

  require(get_min_single_block_recovery_plan(96, 3, 4, "UniformLRC", 99,
                                             {99}, plan),
          "UniformLRC k96 L99 planning failed");
  std::vector<int> l99_sources(24);
  std::iota(l99_sources.begin(), l99_sources.end(), 0);
  require(plan.source_block_ids == l99_sources &&
              plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 99,
          "UniformLRC k96 L99 sources mismatch");

  require(get_min_single_block_recovery_plan(96, 3, 4, "UniformLRC", 96,
                                             {96}, plan),
          "UniformLRC k96 G96 planning failed");
  std::vector<int> g96_sources;
  for (int block = 74; block < 99; ++block)
    if (block != 96)
      g96_sources.push_back(block);
  g96_sources.push_back(102);
  require(plan.source_block_ids == g96_sources &&
              plan.source_block_ids.size() == 25 &&
              plan.logical_group_id == 3 &&
              plan.selected_parity_block_id == 102,
          "UniformLRC k96 G96 sources mismatch");
}

std::vector<ExpectedPlan> hlrc_equation_oracle(int k, int r, int z) {
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_hlrc_matrix(generator.data(), k, r, z);
  const int local_count = k / 16;
  std::vector<ExpectedPlan> equations;
  for (int group = 0; group < local_count; ++group) {
    ExpectedPlan equation;
    equation.group_id = group;
    equation.parity_block_id = k + r + group;
    for (int data = group * 16; data < (group + 1) * 16; ++data)
      equation.sources.push_back(data);
    if (group == 0)
      equation.sources.push_back(k);
    else if (group == local_count / 2)
      equation.sources.push_back(k + 1);
    equation.sources.push_back(equation.parity_block_id);
    equations.push_back(std::move(equation));
  }
  for (int shared = 0; shared < 2; ++shared) {
    ExpectedPlan equation;
    equation.group_id = local_count + shared;
    equation.parity_block_id = k + r + local_count + shared;
    for (int data = 0; data < k; ++data)
      if (generator[static_cast<size_t>(equation.parity_block_id) * k + data])
        equation.sources.push_back(data);
    equation.sources.push_back(equation.parity_block_id);
    equations.push_back(std::move(equation));
  }
  return equations;
}

std::optional<ExpectedPlan> hlrc_plan_oracle(
    int k, int r, int z, int failed, const std::vector<int> &unavailable) {
  const std::unordered_set<int> blocked(unavailable.begin(), unavailable.end());
  const int first_shared = k + r + k / 16;
  ExpectedPlan best;
  bool found = false;
  for (ExpectedPlan equation : hlrc_equation_oracle(k, r, z)) {
    if (std::find(equation.sources.begin(), equation.sources.end(), failed) ==
        equation.sources.end())
      continue;
    if (failed >= first_shared && equation.parity_block_id != failed)
      continue;
    equation.sources.erase(
        std::remove(equation.sources.begin(), equation.sources.end(), failed),
        equation.sources.end());
    if (std::any_of(equation.sources.begin(), equation.sources.end(),
                    [&blocked](int id) { return blocked.count(id); }))
      continue;
    require(get_local_fill_plan(k, r, z, "HLRC", {failed}, equation.sources,
                                equation.coefficients),
            "HLRC oracle equation is not a generator identity");
    require(std::none_of(equation.coefficients.begin(),
                         equation.coefficients.end(),
                         [](unsigned char value) { return value == 0; }),
            "HLRC oracle equation has a zero coefficient");
    if (!found || equation.sources.size() < best.sources.size() ||
        (equation.sources.size() == best.sources.size() &&
         equation.group_id < best.group_id)) {
      found = true;
      best = std::move(equation);
    }
  }
  return found ? std::optional<ExpectedPlan>(std::move(best)) : std::nullopt;
}

void verify_hlrc_case(int k, int r, int z, int failed,
                      const std::vector<int> &unavailable) {
  const auto expected = hlrc_plan_oracle(k, r, z, failed, unavailable);
  SingleBlockRecoveryPlan plan;
  const bool found = get_min_single_block_recovery_plan(
      k, r, z, "HLRC", failed, unavailable, plan);
  require(found == expected.has_value(), "HLRC planner differs from oracle");
  if (!found) {
    require_empty_plan(plan, "HLRC failed plan retained partial state");
    return;
  }
  require(plan.source_block_ids == expected->sources &&
              plan.coefficients == expected->coefficients &&
              plan.logical_group_id == expected->group_id &&
              plan.selected_parity_block_id == expected->parity_block_id &&
              plan.exact_within_original_equations,
          "HLRC plan differs from original-equation oracle");
  std::vector<unsigned char> generator(static_cast<size_t>(k + r + z) * k);
  gen_hlrc_matrix(generator.data(), k, r, z);
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t index = 0; index < plan.source_block_ids.size(); ++index)
      value ^= gf_mul(
          plan.coefficients[index],
          generator[static_cast<size_t>(plan.source_block_ids[index]) * k +
                    column]);
    require(value == generator[static_cast<size_t>(failed) * k + column],
            "HLRC generator identity failed");
  }
}

void verify_hlrc() {
  for (const auto &parameters :
       {std::tuple{64, 2, 6}, std::tuple{96, 2, 8},
        std::tuple{128, 2, 10}}) {
    const auto [k, r, z] = parameters;
    for (int failed = 0; failed < k + r + z; ++failed)
      verify_hlrc_case(k, r, z, failed, {failed});
    for (int failed : {0, k, k + r, k + r + k / 16}) {
      const auto expected = hlrc_plan_oracle(k, r, z, failed, {failed});
      require(expected.has_value(), "HLRC unavailable setup failed");
      verify_hlrc_case(k, r, z, failed,
                       {failed, expected->sources.front()});
    }
  }

  SingleBlockRecoveryPlan plan;
  require(get_min_single_block_recovery_plan(96, 2, 8, "HLRC", 0, {0}, plan),
          "HLRC k96 D0 planning failed");
  std::vector<int> d0;
  for (int id = 1; id <= 15; ++id) d0.push_back(id);
  d0.insert(d0.end(), {96, 98});
  require(plan.source_block_ids == d0 && plan.logical_group_id == 0 &&
              plan.selected_parity_block_id == 98,
          "HLRC k96 D0 source mismatch");
  for (int global : {96, 97})
    require(get_min_single_block_recovery_plan(96, 2, 8, "HLRC", global,
                                               {global}, plan),
            "HLRC k96 global planning failed");
  for (int local = 0; local < 6; ++local) {
    const int failed = 98 + local;
    require(get_min_single_block_recovery_plan(96, 2, 8, "HLRC", failed,
                                               {failed}, plan),
            "HLRC k96 local planning failed");
    std::vector<int> expected;
    for (int id = local * 16; id < (local + 1) * 16; ++id)
      expected.push_back(id);
    if (local == 0) expected.push_back(96);
    if (local == 3) expected.push_back(97);
    require(plan.source_block_ids == expected,
            "HLRC k96 local source mismatch");
  }
  const std::vector<int> u0 = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,
                               18,19,20,21,22,23,24,25,26,27,28,29,30,31,
                               34,35,36,37,38,39,40,41,42,43,44,45,46,47};
  require(get_min_single_block_recovery_plan(96, 2, 8, "HLRC", 104, {104}, plan) &&
              plan.source_block_ids == u0,
          "HLRC k96 U0 source mismatch");
  require(get_min_single_block_recovery_plan(96, 2, 8, "HLRC", 105, {105}, plan),
          "HLRC k96 U1 planning failed");

  const auto local_d1 = hlrc_plan_oracle(96, 2, 8, 1, {1});
  require(local_d1 && local_d1->group_id == 0,
          "HLRC multi-candidate setup failed");
  verify_hlrc_case(96, 2, 8, 1, {1, local_d1->sources.front()});
  std::vector<int> all_blocked{1};
  for (const auto &equation : hlrc_equation_oracle(96, 2, 8))
    if (std::find(equation.sources.begin(), equation.sources.end(), 1) !=
        equation.sources.end())
      all_blocked.push_back(equation.sources.front() == 1
                                ? equation.sources[1]
                                : equation.sources.front());
  verify_hlrc_case(96, 2, 8, 1, all_blocked);
}

void verify_alrc_unavailable() {
  for (const auto parameters :
       {std::tuple{64, 3, 5}, std::tuple{96, 3, 7}, std::tuple{128, 3, 9}}) {
    const auto [k, r, z] = parameters;
    for (int failed : {0, k, k + r}) {
      const auto available =
          enumerate_alrc_original_equations(k, r, z, failed, {failed});
      require(available.has_value(), "ALRC unavailable setup failed");
      const int blocked = available->sources.front();
      const auto expected =
          enumerate_alrc_original_equations(k, r, z, failed, {failed, blocked});
      SingleBlockRecoveryPlan plan;
      const bool found = get_min_single_block_recovery_plan(
          k, r, z, "ALRC", failed, {failed, blocked}, plan);
      require(found == expected.has_value(),
              "ALRC unavailable handling differs from oracle");
      if (found)
        require(plan.source_block_ids == expected->sources &&
                    plan.coefficients == expected->coefficients &&
                    plan.selected_parity_block_id == expected->parity_block_id,
                "ALRC filtered plan differs from oracle");
      else
        require(plan.source_block_ids.empty() && plan.coefficients.empty() &&
                    !plan.exact_within_original_equations,
                "ALRC failed planning returned a partial plan");
    }
  }
}

} // namespace

int main() {
  try {
    for (int failed = 0; failed < 106; ++failed)
      verify(96, 3, 7, failed);
    for (const auto parameters :
         {std::tuple{64, 3, 5}, std::tuple{96, 3, 7}, std::tuple{128, 3, 9}}) {
      const auto [k, r, z] = parameters;
      for (int failed = 0; failed < k + r + z; ++failed)
        verify_alrc(k, r, z, failed);
    }
    verify_alrc_unavailable();
    verify_nlrc();
    verify_azure();
    verify_optimal();
    verify_uniform();
    verify_hlrc();
    for (int failed : {0, 31, 64, 67, 71})
      verify(64, 3, 5, failed);
    for (int failed : {0, 63, 128, 131, 139})
      verify(128, 3, 9, failed);

    SingleBlockRecoveryPlan available_plan;
    require(get_min_single_block_recovery_plan(96, 3, 7, "OLRC", 0, {0},
                                               available_plan),
            "availability setup failed");
    const int additionally_unavailable =
        available_plan.source_block_ids.front();
    const std::optional<ExpectedPlan> filtered_expected =
        enumerate_original_equations(96, 3, 7, 0,
                                     {0, additionally_unavailable});
    SingleBlockRecoveryPlan filtered_plan;
    const bool filtered_found = get_min_single_block_recovery_plan(
        96, 3, 7, "OLRC", 0, {0, additionally_unavailable}, filtered_plan);
    require(
        filtered_found == filtered_expected.has_value(),
        "planner and original-equation enumerator disagree on availability");
    if (filtered_expected) {
      require(std::find(filtered_plan.source_block_ids.begin(),
                        filtered_plan.source_block_ids.end(),
                        additionally_unavailable) ==
                  filtered_plan.source_block_ids.end(),
              "unavailable nonzero source was selected");
      require(
          filtered_plan.source_block_ids == filtered_expected->sources &&
              filtered_plan.coefficients == filtered_expected->coefficients &&
              filtered_plan.logical_group_id == filtered_expected->group_id &&
              filtered_plan.selected_parity_block_id ==
                  filtered_expected->parity_block_id,
          "filtered plan differs from original-equation enumeration");
    } else {
      require(filtered_plan.source_block_ids.empty() &&
                  filtered_plan.coefficients.empty() &&
                  filtered_plan.logical_group_id == -1 &&
                  filtered_plan.selected_parity_block_id == -1 &&
                  !filtered_plan.exact_within_original_equations,
              "failed filtered planning returned a partial plan");
    }

    SingleBlockRecoveryPlan plan;
    require(!get_min_single_block_recovery_plan(96, 3, 7, "HLRC", 0, {0}, plan),
            "invalid HLRC parameters accepted");
    require(!get_min_single_block_recovery_plan(95, 3, 7, "OLRC", 0, {0}, plan),
            "illegal parameters accepted");
    require(
        !get_min_single_block_recovery_plan(96, 3, 7, "OLRC", -1, {-1}, plan),
        "negative id accepted");
    require(!get_min_single_block_recovery_plan(96, 3, 7, "OLRC", 0, {}, plan),
            "missing unavailable accepted");
    require(
        !get_min_single_block_recovery_plan(96, 3, 7, "OLRC", 0, {0, 0}, plan),
        "duplicate unavailable accepted");
    require(!get_min_single_block_recovery_plan(96, 3, 7, "OLRC", 0, {1}, plan),
            "failed missing accepted");
    std::cout
        << "PASS: OLRC, ALRC, NLRC, AzureLRC, OptimalLRC, UniformLRC, and HLRC minimum original-equation "
           "single-block plans\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
