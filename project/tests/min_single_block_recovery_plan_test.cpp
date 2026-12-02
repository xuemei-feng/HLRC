#include "encoder.h"
#include <algorithm>
#include <iostream>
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
} // namespace

int main() {
  try {
    for (int failed = 0; failed < 106; ++failed)
      verify(96, 3, 7, failed);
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
    require(
        !get_min_single_block_recovery_plan(96, 3, 7, "AzureLRC", 0, {0}, plan),
        "unsupported code accepted");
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
    std::cout << "PASS: OLRC minimum original-equation single-block plans\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
