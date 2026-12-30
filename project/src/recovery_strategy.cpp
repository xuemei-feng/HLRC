/**
 * Recovery strategy: multi-block decode plan and single-block recovery
 * group/block ids. Moved from encoder.cpp (get_multi_decode_plan) and
 * encoder_layout.cpp (get_recovery_group_and_block_ids*).
 */
#include "encoder.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ECProject {

int get_block_id_to_local_group_id(const std::string &code_type, int k, int r,
                                   int z, int block_id) {
  if (code_type == "AzureLRC")
    return get_azurelrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "OptimalLRC")
    return get_optimal_lrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "UniformLRC")
    return get_uniform_lrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "UniLRC") {
    if (block_id < k)
      return block_id / (k / z);
    if (block_id < k + r)
      return (block_id - k) / (r / z);
    return block_id - k - r;
  }
  if (code_type == "LotusLRC")
    return get_lotuslrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "NLRC")
    return get_nlrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "ALRC")
    return get_alrc_block_id_to_local_group_id(k, r, z, block_id);
  if (code_type == "OLRC")
    return get_olrc_block_id_to_local_group_id(k, r, z, block_id);
  throw std::runtime_error("unknown code type for local group id: " +
                           code_type);
}

bool blocks_same_local_group(const std::string &code_type, int k, int r, int z,
                             int block_id0, int block_id1) {
  return get_block_id_to_local_group_id(code_type, k, r, z, block_id0) ==
         get_block_id_to_local_group_id(code_type, k, r, z, block_id1);
}

TwoBlockRecoveryMode
select_two_block_recovery_mode(const std::string &code_type, int k, int r,
                               int z, int block_id0, int block_id1) {
  if (!blocks_same_local_group(code_type, k, r, z, block_id0, block_id1))
    return TwoBlockRecoveryMode::TwoSingleBlock;
  if (code_type == "LotusLRC")
    return TwoBlockRecoveryMode::LotusSameGroupPlanBased;
  return TwoBlockRecoveryMode::GlobalThenSingle;
}

namespace {

// Solve A x = y over GF(2^8). A is (numEq x numVar) row-major, y is length
// numEq. Returns true and fills x (length numVar) iff a consistent solution
// exists.
bool gf_solve_rect(std::vector<unsigned char> A, std::vector<unsigned char> y,
                   int numEq, int numVar, std::vector<unsigned char> &x) {
  std::vector<int> pivot_col(numEq, -1);
  int row = 0;
  for (int col = 0; col < numVar && row < numEq; ++col) {
    int sel = -1;
    for (int rr = row; rr < numEq; ++rr) {
      if (A[rr * numVar + col] != 0) {
        sel = rr;
        break;
      }
    }
    if (sel == -1)
      continue;
    if (sel != row) {
      for (int c = 0; c < numVar; ++c)
        std::swap(A[row * numVar + c], A[sel * numVar + c]);
      std::swap(y[row], y[sel]);
    }
    unsigned char inv = gf_inv(A[row * numVar + col]);
    for (int c = 0; c < numVar; ++c)
      A[row * numVar + c] = gf_mul(A[row * numVar + c], inv);
    y[row] = gf_mul(y[row], inv);
    for (int rr = 0; rr < numEq; ++rr) {
      if (rr == row)
        continue;
      unsigned char f = A[rr * numVar + col];
      if (f == 0)
        continue;
      for (int c = 0; c < numVar; ++c)
        A[rr * numVar + c] ^= gf_mul(f, A[row * numVar + c]);
      y[rr] ^= gf_mul(f, y[row]);
    }
    pivot_col[row] = col;
    ++row;
  }
  for (int rr = 0; rr < numEq; ++rr) {
    bool all_zero = true;
    for (int c = 0; c < numVar; ++c)
      if (A[rr * numVar + c] != 0) {
        all_zero = false;
        break;
      }
    if (all_zero && y[rr] != 0)
      return false; // inconsistent
  }
  x.assign(numVar, 0);
  for (int rr = 0; rr < numEq; ++rr)
    if (pivot_col[rr] >= 0)
      x[pivot_col[rr]] = y[rr];
  return true;
}

// Pick an independent subset (a basis) of the given candidate generator rows.
// gen is the (k+r+z) x k generator matrix; each candidate is a block id (row
// index).
std::vector<int> gf_pick_basis(const unsigned char *gen, int k,
                               const std::vector<int> &candidates) {
  std::vector<int> chosen;
  std::vector<unsigned char> ech; // echelon rows, length k each
  std::vector<int> pcol;
  for (int cand : candidates) {
    std::vector<unsigned char> row(gen + (size_t)cand * k,
                                   gen + (size_t)cand * k + k);
    for (size_t i = 0; i < pcol.size(); ++i) {
      unsigned char f = row[pcol[i]];
      if (f == 0)
        continue;
      for (int c = 0; c < k; ++c)
        row[c] ^= gf_mul(f, ech[i * k + c]);
    }
    int piv = -1;
    for (int c = 0; c < k; ++c)
      if (row[c] != 0) {
        piv = c;
        break;
      }
    if (piv == -1)
      continue; // dependent on already-chosen rows
    unsigned char inv = gf_inv(row[piv]);
    for (int c = 0; c < k; ++c)
      row[c] = gf_mul(row[c], inv);
    ech.insert(ech.end(), row.begin(), row.end());
    pcol.push_back(piv);
    chosen.push_back(cand);
  }
  return chosen;
}

} // namespace

bool get_lotus_two_block_local_plan(
    int k, int r, int z, const std::vector<int> &failed_block_indexes,
    const std::vector<int> &recovery_order, std::vector<int> &chosen_sources,
    std::vector<unsigned char> &full_coeffs) {
  chosen_sources.clear();
  full_coeffs.clear();
  if (failed_block_indexes.size() != 2)
    return false;
  int f0 = failed_block_indexes[0];
  int f1 = failed_block_indexes[1];
  int lg0 = get_lotuslrc_block_id_to_local_group_id(k, r, z, f0);
  int lg1 = get_lotuslrc_block_id_to_local_group_id(k, r, z, f1);
  if (lg0 != lg1)
    return false;

  const int nrows = k + r + z;
  std::vector<unsigned char> gen((size_t)nrows * k, 0);
  gen_lotuslrc_matrix(gen.data(), k, r, z);

  // Surviving blocks of the failed blocks' local group.
  std::vector<int> survivors;
  for (int b = 0; b < nrows; ++b) {
    if (b == f0 || b == f1)
      continue;
    if (get_lotuslrc_block_id_to_local_group_id(k, r, z, b) == lg0)
      survivors.push_back(b);
  }

  std::vector<int> chosen = gf_pick_basis(gen.data(), k, survivors);
  const int D = static_cast<int>(chosen.size());
  if (D == 0)
    return false;

  const int R = static_cast<int>(recovery_order.size());
  full_coeffs.assign((size_t)R * D, 0);
  for (int rr = 0; rr < R; ++rr) {
    int f = recovery_order[rr];
    // Solve sum_i coeff_i * gen[chosen_i] = gen[f] (k equations, D unknowns).
    std::vector<unsigned char> A((size_t)k * D, 0), y(k, 0);
    for (int eq = 0; eq < k; ++eq) {
      for (int i = 0; i < D; ++i)
        A[(size_t)eq * D + i] = gen[(size_t)chosen[i] * k + eq];
      y[eq] = gen[(size_t)f * k + eq];
    }
    std::vector<unsigned char> coeff;
    if (!gf_solve_rect(std::move(A), std::move(y), k, D, coeff))
      return false; // failed block not in local span -> caller falls back to
                    // global
    for (int i = 0; i < D; ++i)
      full_coeffs[(size_t)rr * D + i] = coeff[i];
  }
  chosen_sources = std::move(chosen);
  return true;
}

namespace {

// Build the full (k+r+z) x k generator matrix for the given code type.
bool build_generator_matrix(const std::string &code_type, int k, int r, int z,
                            std::vector<unsigned char> &gen) {
  gen.assign(static_cast<size_t>(k + r + z) * k, 0);
  if (code_type == "UniLRC")
    gen_unilrc_matrix(gen.data(), k, r, z);
  else if (code_type == "AzureLRC")
    gen_azure_lrc_matrix(gen.data(), k, r, z);
  else if (code_type == "OptimalLRC")
    gen_optimal_lrc_matrix(gen.data(), k, r, z);
  else if (code_type == "UniformLRC")
    gen_uniform_lrc_matrix(gen.data(), k, r, z);
  else if (code_type == "LotusLRC")
    gen_lotuslrc_matrix(gen.data(), k, r, z);
  else if (code_type == "HLRC")
    gen_hlrc_matrix(gen.data(), k, r, z);
  else if (code_type == "NLRC")
    gen_nlrc_matrix(gen.data(), k, r, z);
  else if (code_type == "ALRC")
    gen_alrc_matrix(gen.data(), k, r, z);
  else if (code_type == "OLRC")
    gen_olrc_matrix(gen.data(), k, r, z);
  else
    return false;
  return true;
}

bool verify_single_equation(const std::vector<unsigned char> &gen, int k,
                            int failed, const std::vector<int> &sources,
                            const std::vector<unsigned char> &coefficients) {
  if (sources.size() != coefficients.size())
    return false;
  for (int column = 0; column < k; ++column) {
    unsigned char value = 0;
    for (size_t i = 0; i < sources.size(); ++i)
      value ^= gf_mul(coefficients[i],
                      gen[static_cast<size_t>(sources[i]) * k + column]);
    if (value != gen[static_cast<size_t>(failed) * k + column])
      return false;
  }
  return true;
}

struct HlrcOriginalEquation {
  int logical_id;
  int check_block_id;
  std::vector<int> members;
};

std::vector<HlrcOriginalEquation> get_hlrc_original_equations(
    int k, int r, int z, const std::vector<unsigned char> &gen) {
  const int local_group_count = k / 16;
  std::vector<HlrcOriginalEquation> equations;
  equations.reserve(static_cast<size_t>(local_group_count + 2));
  for (int group = 0; group < local_group_count; ++group) {
    HlrcOriginalEquation equation{group, k + r + group, {}};
    for (int data = group * 16; data < (group + 1) * 16; ++data)
      equation.members.push_back(data);
    if (group == 0)
      equation.members.push_back(k);
    else if (group == local_group_count / 2)
      equation.members.push_back(k + 1);
    equation.members.push_back(equation.check_block_id);
    equations.push_back(std::move(equation));
  }
  for (int shared = 0; shared < 2; ++shared) {
    const int check = k + r + local_group_count + shared;
    HlrcOriginalEquation equation{local_group_count + shared, check, {}};
    for (int data = 0; data < k; ++data)
      if (gen[static_cast<size_t>(check) * k + data] != 0)
        equation.members.push_back(data);
    equation.members.push_back(check);
    equations.push_back(std::move(equation));
  }
  return equations;
}

bool get_hlrc_single_block_recovery_plan(
    int k, int r, int z, int failed_block_id,
    const std::unordered_set<int> &unavailable,
    const std::vector<unsigned char> &gen, SingleBlockRecoveryPlan &plan) {
  const int first_shared = k + r + k / 16;
  const auto equations = get_hlrc_original_equations(k, r, z, gen);
  bool found = false;
  for (const auto &equation : equations) {
    if (std::find(equation.members.begin(), equation.members.end(),
                  failed_block_id) == equation.members.end())
      continue;
    if (failed_block_id >= first_shared &&
        equation.check_block_id != failed_block_id)
      continue;
    std::vector<int> sources;
    for (int member : equation.members)
      if (member != failed_block_id)
        sources.push_back(member);
    if (sources.empty() ||
        std::any_of(sources.begin(), sources.end(),
                    [&unavailable](int source) {
                      return unavailable.count(source) != 0;
                    }))
      continue;
    std::vector<unsigned char> coefficients;
    if (!get_local_fill_plan(k, r, z, "HLRC", {failed_block_id}, sources,
                             coefficients) ||
        std::any_of(coefficients.begin(), coefficients.end(),
                    [](unsigned char coefficient) {
                      return coefficient == 0;
                    }) ||
        !verify_single_equation(gen, k, failed_block_id, sources,
                                coefficients))
      continue;
    if (!found || sources.size() < plan.source_block_ids.size() ||
        (sources.size() == plan.source_block_ids.size() &&
         equation.logical_id < plan.logical_group_id)) {
      found = true;
      plan.source_block_ids = std::move(sources);
      plan.coefficients = std::move(coefficients);
      plan.logical_group_id = equation.logical_id;
      plan.selected_parity_block_id = equation.check_block_id;
      plan.exact_within_original_equations = true;
    }
  }
  return found;
}

bool get_uniform_single_block_recovery_plan(
    int k, int r, int z, int failed_block_id,
    const std::unordered_set<int> &unavailable,
    const std::vector<unsigned char> &gen, SingleBlockRecoveryPlan &plan) {
  const auto bounds = get_uniform_lrc_data_like_group_bounds(k, r, z);
  int group = -1;
  if (failed_block_id < k + r) {
    for (int candidate = 0; candidate < z; ++candidate)
      if (failed_block_id >= bounds[candidate].first &&
          failed_block_id < bounds[candidate].second) {
        group = candidate;
        break;
      }
  } else {
    group = failed_block_id - k - r;
  }
  if (group < 0 || group >= z)
    return false;

  const int local_parity = k + r + group;
  std::vector<int> sources;
  for (int block = bounds[group].first; block < bounds[group].second; ++block)
    if (block != failed_block_id)
      sources.push_back(block);
  if (failed_block_id != local_parity)
    sources.push_back(local_parity);
  if (sources.empty() ||
      std::any_of(sources.begin(), sources.end(),
                  [&unavailable](int source) {
                    return unavailable.count(source) != 0;
                  }))
    return false;

  std::vector<unsigned char> coefficients;
  if (!get_local_fill_plan(k, r, z, "UniformLRC", {failed_block_id},
                           sources, coefficients) ||
      std::any_of(coefficients.begin(), coefficients.end(),
                  [](unsigned char coefficient) {
                    return coefficient == 0;
                  }) ||
      !verify_single_equation(gen, k, failed_block_id, sources, coefficients))
    return false;

  plan.source_block_ids = std::move(sources);
  plan.coefficients = std::move(coefficients);
  plan.logical_group_id = group;
  plan.selected_parity_block_id = local_parity;
  plan.exact_within_original_equations = true;
  return true;
}

} // namespace

bool get_min_single_block_recovery_plan(int k, int r, int z,
                                        const std::string &code_type,
                                        int failed_block_id,
                                        const std::vector<int> &unavailable_ids,
                                        SingleBlockRecoveryPlan &plan) {
  plan = SingleBlockRecoveryPlan{};
  const bool standard_parameters = (k == 64 && r == 3 && z == 5) ||
                                   (k == 96 && r == 3 && z == 7) ||
                                   (k == 128 && r == 3 && z == 9);
  const bool azure_parameters = (k == 64 && r == 3 && z == 3) ||
                                (k == 96 && r == 3 && z == 4) ||
                                (k == 128 && r == 3 && z == 5);
  const bool optimal_parameters = azure_parameters;
  const bool uniform_parameters = azure_parameters;
  const bool hlrc_parameters = (k == 64 && r == 2 && z == 6) ||
                               (k == 96 && r == 2 && z == 8) ||
                               (k == 128 && r == 2 && z == 10);
  if ((code_type == "AzureLRC" && !azure_parameters) ||
      (code_type == "OptimalLRC" && !optimal_parameters) ||
      (code_type == "UniformLRC" && !uniform_parameters) ||
      (code_type == "HLRC" && !hlrc_parameters) ||
      ((code_type == "OLRC" || code_type == "ALRC" || code_type == "NLRC") &&
       !standard_parameters) ||
      (code_type != "AzureLRC" && code_type != "OptimalLRC" &&
       code_type != "UniformLRC" && code_type != "HLRC" &&
       code_type != "OLRC" && code_type != "ALRC" &&
       code_type != "NLRC"))
    return false;
  const int block_count = k + r + z;
  if (failed_block_id < 0 || failed_block_id >= block_count ||
      unavailable_ids.empty())
    return false;
  std::unordered_set<int> unavailable;
  for (int block_id : unavailable_ids)
    if (block_id < 0 || block_id >= block_count ||
        !unavailable.insert(block_id).second)
      return false;
  if (!unavailable.count(failed_block_id))
    return false;
  std::vector<unsigned char> gen;
  if (!build_generator_matrix(code_type, k, r, z, gen))
    return false;

  if (code_type == "UniformLRC")
    return get_uniform_single_block_recovery_plan(
        k, r, z, failed_block_id, unavailable, gen, plan);
  if (code_type == "HLRC")
    return get_hlrc_single_block_recovery_plan(
        k, r, z, failed_block_id, unavailable, gen, plan);

  if (code_type == "OptimalLRC") {
    const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
    std::vector<int> candidate_groups;
    if (failed_block_id < k) {
      for (int group = 0; group < z; ++group)
        if (failed_block_id >= bounds[group].first &&
            failed_block_id < bounds[group].second) {
          candidate_groups.push_back(group);
          break;
        }
    } else if (failed_block_id >= k + r) {
      candidate_groups.push_back(failed_block_id - k - r);
    } else {
      candidate_groups.resize(z);
      std::iota(candidate_groups.begin(), candidate_groups.end(), 0);
    }
    if (candidate_groups.empty())
      return false;

    bool found = false;
    for (int group : candidate_groups) {
      const int local_parity = k + r + group;
      std::vector<int> sources;
      for (int data = bounds[group].first; data < bounds[group].second; ++data)
        if (data != failed_block_id)
          sources.push_back(data);
      for (int global = k; global < k + r; ++global)
        if (global != failed_block_id)
          sources.push_back(global);
      if (local_parity != failed_block_id)
        sources.push_back(local_parity);
      if (std::any_of(sources.begin(), sources.end(),
                      [&unavailable](int source) {
                        return unavailable.count(source) != 0;
                      }))
        continue;

      std::vector<unsigned char> coefficients;
      if (!get_local_fill_plan(k, r, z, code_type, {failed_block_id}, sources,
                               coefficients) ||
          std::any_of(coefficients.begin(), coefficients.end(),
                      [](unsigned char coefficient) {
                        return coefficient == 0;
                      }) ||
          !verify_single_equation(gen, k, failed_block_id, sources,
                                  coefficients))
        continue;
      if (!found || sources.size() < plan.source_block_ids.size() ||
          (sources.size() == plan.source_block_ids.size() &&
           group < plan.logical_group_id)) {
        found = true;
        plan.source_block_ids = std::move(sources);
        plan.coefficients = std::move(coefficients);
        plan.logical_group_id = group;
        plan.selected_parity_block_id = local_parity;
        plan.exact_within_original_equations = true;
      }
    }
    return found;
  }

  if (code_type == "AzureLRC") {
    std::vector<int> sources;
    int logical_group_id = -1;
    int parity_block_id = failed_block_id;
    if (failed_block_id < k) {
      const auto bounds = get_azure_lrc_local_group_bounds(k, z);
      for (int group = 0; group < z; ++group) {
        if (failed_block_id >= bounds[group].first &&
            failed_block_id < bounds[group].second) {
          logical_group_id = group;
          parity_block_id = k + r + group;
          break;
        }
      }
      if (logical_group_id < 0)
        return false;
      const size_t row = static_cast<size_t>(parity_block_id) * k;
      for (int data = 0; data < k; ++data)
        if (data != failed_block_id && gen[row + data] != 0)
          sources.push_back(data);
      sources.push_back(parity_block_id);
    } else {
      if (failed_block_id >= k + r)
        logical_group_id = failed_block_id - k - r;
      const size_t row = static_cast<size_t>(failed_block_id) * k;
      for (int data = 0; data < k; ++data)
        if (gen[row + data] != 0)
          sources.push_back(data);
    }
    if (sources.empty() ||
        std::any_of(sources.begin(), sources.end(), [&unavailable](int source) {
          return unavailable.count(source) != 0;
        }))
      return false;
    std::vector<unsigned char> coefficients;
    if (!get_local_fill_plan(k, r, z, code_type, {failed_block_id}, sources,
                             coefficients) ||
        std::any_of(
            coefficients.begin(), coefficients.end(),
            [](unsigned char coefficient) { return coefficient == 0; }) ||
        !verify_single_equation(gen, k, failed_block_id, sources, coefficients))
      return false;
    plan.source_block_ids = std::move(sources);
    plan.coefficients = std::move(coefficients);
    plan.logical_group_id = logical_group_id;
    plan.selected_parity_block_id = parity_block_id;
    plan.exact_within_original_equations = true;
    return true;
  }

  if (code_type == "ALRC" && failed_block_id >= k && failed_block_id < k + r) {
    std::vector<int> sources;
    std::vector<unsigned char> coefficients;
    for (int data = 0; data < k; ++data) {
      const unsigned char coefficient =
          gen[static_cast<size_t>(failed_block_id) * k + data];
      if (coefficient != 0) {
        sources.push_back(data);
        coefficients.push_back(coefficient);
      }
    }
    if (sources.empty() ||
        std::any_of(sources.begin(), sources.end(),
                    [&unavailable](int source) {
                      return unavailable.count(source) != 0;
                    }) ||
        !verify_single_equation(gen, k, failed_block_id, sources, coefficients))
      return false;
    plan.source_block_ids = std::move(sources);
    plan.coefficients = std::move(coefficients);
    plan.logical_group_id = -1;
    plan.selected_parity_block_id = failed_block_id;
    plan.exact_within_original_equations = true;
    return true;
  }

  std::vector<std::vector<int>> groups;
  if (code_type == "OLRC")
    groups = get_olrc_local_group_block_ids(k, r, z);
  else if (code_type == "ALRC")
    groups = get_alrc_local_group_block_ids(k, r, z);
  else
    groups = get_nlrc_local_group_block_ids(k, r, z);
  bool found = false;
  for (size_t group_id = 0; group_id < groups.size(); ++group_id) {
    const auto &group = groups[group_id];
    if (std::find(group.begin(), group.end(), failed_block_id) == group.end())
      continue;
    std::vector<int> parity_block_ids;
    for (int block_id : group)
      if (block_id >= k + r)
        parity_block_ids.push_back(block_id);
    for (int parity_block_id : parity_block_ids) {
      if (code_type == "ALRC" && failed_block_id >= k + r &&
          parity_block_id != failed_block_id)
        continue;
      std::vector<int> candidate_sources;
      if (code_type == "ALRC") {
        for (int data = 0; data < k; ++data) {
          if (gen[static_cast<size_t>(parity_block_id) * k + data] != 0 &&
              data != failed_block_id)
            candidate_sources.push_back(data);
        }
        if (failed_block_id < k)
          candidate_sources.push_back(parity_block_id);
      } else {
        for (int block_id : group) {
          const bool data_or_global = block_id < k + r;
          if (block_id != failed_block_id &&
              (data_or_global || block_id == parity_block_id))
            candidate_sources.push_back(block_id);
        }
      }
      std::vector<unsigned char> candidate_coefficients;
      if (!get_local_fill_plan(k, r, z, code_type, {failed_block_id},
                               candidate_sources, candidate_coefficients))
        continue;
      std::vector<int> sources;
      for (size_t i = 0; i < candidate_sources.size(); ++i)
        if (candidate_coefficients[i] != 0)
          sources.push_back(candidate_sources[i]);
      if (sources.empty() || std::any_of(sources.begin(), sources.end(),
                                         [&unavailable](int source) {
                                           return unavailable.count(source) !=
                                                  0;
                                         }))
        continue;
      std::vector<unsigned char> coefficients;
      if (!get_local_fill_plan(k, r, z, code_type, {failed_block_id}, sources,
                               coefficients) ||
          std::any_of(
              coefficients.begin(), coefficients.end(),
              [](unsigned char coefficient) { return coefficient == 0; }) ||
          !verify_single_equation(gen, k, failed_block_id, sources,
                                  coefficients))
        continue;
      const bool better =
          !found || sources.size() < plan.source_block_ids.size() ||
          (sources.size() == plan.source_block_ids.size() &&
           (static_cast<int>(group_id) < plan.logical_group_id ||
            (static_cast<int>(group_id) == plan.logical_group_id &&
             (parity_block_id < plan.selected_parity_block_id ||
              (parity_block_id == plan.selected_parity_block_id &&
               sources < plan.source_block_ids)))));
      if (better) {
        found = true;
        plan.source_block_ids = std::move(sources);
        plan.coefficients = std::move(coefficients);
        plan.logical_group_id = static_cast<int>(group_id);
        plan.selected_parity_block_id = parity_block_id;
        plan.exact_within_original_equations = true;
      }
    }
  }
  return found;
}

bool get_local_fill_plan(int k, int r, int z, const std::string &code_type,
                         const std::vector<int> &leftover_block_ids,
                         const std::vector<int> &source_block_ids,
                         std::vector<unsigned char> &coeffs) {
  coeffs.clear();
  const int R = static_cast<int>(leftover_block_ids.size());
  const int S = static_cast<int>(source_block_ids.size());
  if (R == 0 || S == 0)
    return false;

  const int nrows = k + r + z;
  std::vector<unsigned char> gen;
  if (!build_generator_matrix(code_type, k, r, z, gen)) {
    std::cerr << "Error: get_local_fill_plan unsupported code type "
              << code_type << std::endl;
    return false;
  }
  for (int bid : source_block_ids)
    if (bid < 0 || bid >= nrows)
      return false;
  for (int bid : leftover_block_ids)
    if (bid < 0 || bid >= nrows)
      return false;

  coeffs.assign(static_cast<size_t>(R) * S, 0);
  for (int rr = 0; rr < R; ++rr) {
    const int f = leftover_block_ids[rr];
    // Solve sum_i coeff_i * gen[source_i] = gen[f]  (k equations, S unknowns)
    // over GF(2^8).
    std::vector<unsigned char> A(static_cast<size_t>(k) * S, 0), y(k, 0);
    for (int eq = 0; eq < k; ++eq) {
      for (int i = 0; i < S; ++i)
        A[static_cast<size_t>(eq) * S + i] =
            gen[static_cast<size_t>(source_block_ids[i]) * k + eq];
      y[eq] = gen[static_cast<size_t>(f) * k + eq];
    }
    std::vector<unsigned char> coeff;
    if (!gf_solve_rect(std::move(A), std::move(y), k, S, coeff))
      return false; // leftover not in the span of the provided sources
    for (int i = 0; i < S; ++i)
      coeffs[static_cast<size_t>(rr) * S + i] = coeff[i];
  }
  return true;
}

bool get_global_decode_plan(int k, int r, int z, const std::string &code_type,
                            const std::vector<int> &failed_block_indexes,
                            std::vector<int> &global_decode_block_indexes,
                            const std::vector<int> *local_source_block_ids,
                            unsigned char *local_matrix, int &rows, int &cols,
                            const std::vector<int> *recovery_block_indexes) {
  std::vector<int> recovery_order;
  if (recovery_block_indexes != nullptr && !recovery_block_indexes->empty()) {
    std::unordered_set<int> failed_set_early(failed_block_indexes.begin(),
                                             failed_block_indexes.end());
    for (int bid : *recovery_block_indexes) {
      if (!failed_set_early.count(bid)) {
        std::cerr << "Error: get_global_decode_plan recovery block id " << bid
                  << " is not in failed_block_indexes" << std::endl;
        global_decode_block_indexes.clear();
        rows = cols = 0;
        return false;
      }
    }
    recovery_order = *recovery_block_indexes;
  } else {
    recovery_order = failed_block_indexes;
  }
  const int R = static_cast<int>(recovery_order.size());
  if (R == 0) {
    global_decode_block_indexes.clear();
    rows = cols = 0;
    return false;
  }

  // LotusLRC: true two-block same-local-group local recovery (one round).
  // Reads only this local group's surviving blocks and produces a 2-row
  // coefficient matrix, so the existing multi-block transport returns 2 x
  // BlockSize per helper. Falls through to the generic global k x k plan if the
  // local span is insufficient.
  if (code_type == "LotusLRC" && failed_block_indexes.size() == 2) {
    std::vector<int> chosen;
    std::vector<unsigned char> full_coeffs;
    if (get_lotus_two_block_local_plan(k, r, z, failed_block_indexes,
                                       recovery_order, chosen, full_coeffs)) {
      global_decode_block_indexes = chosen;
      rows = R;
      cols = 0;
      const int D = static_cast<int>(chosen.size());
      if (local_source_block_ids != nullptr && local_matrix != nullptr) {
        cols = static_cast<int>(local_source_block_ids->size());
        for (int rr = 0; rr < R; ++rr) {
          for (int i = 0; i < cols; ++i) {
            int local_bid = (*local_source_block_ids)[i];
            int j = -1;
            for (int jj = 0; jj < D; ++jj) {
              if (chosen[jj] == local_bid) {
                j = jj;
                break;
              }
            }
            local_matrix[rr * cols + i] =
                (j >= 0) ? full_coeffs[(size_t)rr * D + j] : 0;
          }
        }
      }
      return true;
    }
    // else: not locally recoverable -> fall through to generic global plan
  }

  int m = k + r;
  int nrows = k + r + z;
  unsigned char gen_matrix[k * (k + r + z)];
  memset(gen_matrix, 0, k * (k + r + z));
  if (code_type == "UniLRC") {
    gen_unilrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "AzureLRC") {
    gen_azure_lrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "OptimalLRC") {
    gen_optimal_lrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "UniformLRC") {
    gen_uniform_lrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "LotusLRC") {
    gen_lotuslrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "HLRC") {
    gen_hlrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "NLRC") {
    gen_nlrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "ALRC") {
    gen_alrc_matrix(gen_matrix, k, r, z);
  } else if (code_type == "OLRC") {
    gen_olrc_matrix(gen_matrix, k, r, z);
  } else {
    std::cerr << "Error: Unsupported code type " << code_type << std::endl;
    return false;
  }

  // build failed set
  std::unordered_map<int, bool> failed_map;
  for (int idx : failed_block_indexes)
    failed_map[idx] = true;

  // Prefer first m rows (global rows). Collect candidate rows (non-failed).
  std::vector<int> candidates;
  for (int i = 0; i < m; i++) {
    if (!failed_map.count(i))
      candidates.push_back(i);
  }
  // If not enough, append ALL non-failed local-parity rows (do NOT stop at k).
  // Stopping early only ever adds the first local parity (group 0), so
  // recovering blocks whose missing coordinates are only covered by a later
  // group's local parity (e.g. group 1's parity row k+r+1) would be left
  // rank-deficient and fail, even though it is recoverable. Gaussian
  // elimination below picks the k independent rows from the full pool, so the
  // extra candidates are only used when needed.
  if ((int)candidates.size() < k) {
    for (int i = m; i < nrows; i++) {
      if (!failed_map.count(i))
        candidates.push_back(i);
    }
  }

  // If still fewer than k rows, cannot form left-inverse
  if ((int)candidates.size() < k) {
    global_decode_block_indexes.clear();
    rows = cols = 0;
    return false;
  }

  // Find k linearly independent rows among candidates using Gaussian
  // elimination (GF)
  int M = (int)candidates.size();
  unsigned char *mat = new unsigned char[M * k];
  // copy candidate rows into mat (row-major: M x k)
  for (int i = 0; i < M; i++) {
    int gro = candidates[i];
    for (int c = 0; c < k; c++)
      mat[i * k + c] = gen_matrix[gro * k + c];
  }

  int cur = 0; // current pivot row index in mat
  for (int col = 0; col < k && cur < M; col++) {
    // find row with non-zero in this column
    int sel = -1;
    for (int row = cur; row < M; row++) {
      if (mat[row * k + col] != 0) {
        sel = row;
        break;
      }
    }
    if (sel == -1)
      continue; // no pivot in this column

    // swap sel and cur (both in mat and candidates)
    if (sel != cur) {
      for (int c = 0; c < k; c++) {
        unsigned char tmp = mat[cur * k + c];
        mat[cur * k + c] = mat[sel * k + c];
        mat[sel * k + c] = tmp;
      }
      int tmpidx = candidates[cur];
      candidates[cur] = candidates[sel];
      candidates[sel] = tmpidx;
    }

    // normalize pivot row: make pivot == 1
    unsigned char pivot = mat[cur * k + col];
    unsigned char inv_pivot = gf_inv(pivot);
    for (int c = col; c < k; c++)
      mat[cur * k + c] = gf_mul(mat[cur * k + c], inv_pivot);

    // eliminate this column in all other rows
    for (int row = 0; row < M; row++) {
      if (row == cur)
        continue;
      unsigned char factor = mat[row * k + col];
      if (factor == 0)
        continue;
      for (int c = col; c < k; c++) {
        mat[row * k + c] ^= gf_mul(factor, mat[cur * k + c]);
      }
    }

    cur++;
  }

  // check if we found k independent rows (need cur >= k)
  if (cur < k) {
    delete[] mat;
    global_decode_block_indexes.clear();
    rows = cols = 0;
    return false;
  }

  // selected rows are candidates[0..k-1]
  std::vector<int> chosen(k);
  for (int i = 0; i < k; i++)
    chosen[i] = candidates[i];

  // build tempM from chosen rows (k x k) and compute inverse
  unsigned char *tempM = new unsigned char[k * k];
  for (int row = 0; row < k; row++) {
    int global_row = chosen[row];
    for (int col = 0; col < k; col++) {
      tempM[row * k + col] = gen_matrix[global_row * k + col];
    }
  }
  unsigned char *invM = new unsigned char[k * k];
  if (gf_invert_matrix(tempM, invM, k) != 0) {
    // unexpected: invert failed though rows are independent; return empty
    delete[] mat;
    delete[] tempM;
    delete[] invM;
    global_decode_block_indexes.clear();
    rows = cols = 0;
    return false;
  }

  // global_decode_block_indexes = chosen (sources)
  global_decode_block_indexes = chosen;

  // For each failed block, compute global coefficients c = G_row_failed * invM
  int F = static_cast<int>(failed_block_indexes.size());
  int K = static_cast<int>(global_decode_block_indexes.size());
  cols = 0;
  std::vector<unsigned char> full_coeffs(F * K);
  for (int f = 0; f < F; ++f) {
    int fidx = failed_block_indexes[f];
    unsigned char *coeff = new unsigned char[K];
    gf_mul_vect_matrix(gen_matrix + fidx * k, invM, coeff, K);
    for (int j = 0; j < K; ++j) {
      full_coeffs[f * K + j] = coeff[j];
    }
    delete[] coeff;
  }

  rows = R;

  // If caller requested a local matrix, project global coefficients onto its
  // local sources
  if (local_source_block_ids != nullptr && local_matrix != nullptr) {
    cols = static_cast<int>(local_source_block_ids->size());
    for (int rr = 0; rr < R; ++rr) {
      const int want_bid = recovery_order[rr];
      int f_row = -1;
      for (int f = 0; f < F; ++f) {
        if (failed_block_indexes[f] == want_bid) {
          f_row = f;
          break;
        }
      }
      if (f_row < 0) {
        delete[] mat;
        delete[] tempM;
        delete[] invM;
        global_decode_block_indexes.clear();
        rows = cols = 0;
        return false;
      }
      for (int i = 0; i < cols; ++i) {
        int local_bid = (*local_source_block_ids)[i];
        int j_global = -1;
        for (int j = 0; j < K; ++j) {
          if (global_decode_block_indexes[j] == local_bid) {
            j_global = j;
            break;
          }
        }
        unsigned char val = 0;
        if (j_global != -1) {
          val = full_coeffs[f_row * K + j_global];
        }
        local_matrix[rr * cols + i] = val;
      }
    }
  }

  delete[] mat;
  delete[] tempM;
  delete[] invM;
  return true;
}

/* ----- Recovery group and block ids ----- */

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids(const std::string &code_type, int k, int r,
                                 int z, int failed_block_id) {
  if (code_type == "AzureLRC")
    return get_recovery_group_and_block_ids_azurelrc(k, r, z, failed_block_id);
  else if (code_type == "OptimalLRC")
    return get_recovery_group_and_block_ids_optimal_lrc(k, r, z,
                                                        failed_block_id);
  else if (code_type == "UniformLRC")
    return get_recovery_group_and_block_ids_uniform_lrc(k, r, z,
                                                        failed_block_id);
  else if (code_type == "UniLRC")
    return get_recovery_group_and_block_ids_unilrc(k, r, z, failed_block_id);
  else if (code_type == "LotusLRC")
    return get_recovery_group_and_block_ids_lotuslrc(k, r, z, failed_block_id);
  else if (code_type == "HLRC")
    return get_recovery_group_and_block_ids_hlrc(k, r, z, failed_block_id);
  else if (code_type == "OLRC") {
    std::vector<int> sources;
    if (k == 64 && r == 3 && z == 5) {
      if (failed_block_id == 67) {
        for (int id = 0; id <= 20; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {64, 65, 66});
      } else if (failed_block_id == 71) {
        for (int id = 42; id <= 63; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {64, 65, 66});
      } else
        return {};
    } else if (k == 96 && r == 3 && z == 7) {
      if (failed_block_id != 0 && failed_block_id != k + r)
        return {};
      for (int id = (failed_block_id == 0 ? 1 : 0); id <= 23; ++id)
        sources.push_back(id);
      if (failed_block_id == 0)
        sources.push_back(k + r);
      sources.insert(sources.end(), {96, 97, 98});
    } else if (k == 128 && r == 3 && z == 9) {
      if (failed_block_id == 131) {
        for (int id = 0; id <= 24; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {128, 129, 130});
      } else if (failed_block_id == 135) {
        for (int id = 50; id <= 75; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {128, 129, 130});
      } else
        return {};
    } else
      return {};
    const auto placement = get_olrc_block_id_to_group_id(k, r, z);
    std::vector<std::pair<int, std::vector<int>>> plan;
    for (int source : sources) {
      const int physical = placement.at(source);
      auto it =
          std::find_if(plan.begin(), plan.end(), [physical](const auto &entry) {
            return entry.first == physical;
          });
      if (it == plan.end())
        plan.push_back({physical, {source}});
      else
        it->second.push_back(source);
    }
    return plan;
  } else if (code_type == "ALRC") {
    std::vector<int> sources;
    if (k == 64 && r == 3 && z == 5) {
      if (failed_block_id == 67)
        for (int id = 0; id <= 20; ++id)
          sources.push_back(id);
      else if (failed_block_id == 71)
        for (int id = 42; id <= 63; ++id)
          sources.push_back(id);
      else if (failed_block_id == 64)
        for (int id = 0; id <= 63; ++id)
          sources.push_back(id);
      else
        return {};
    } else if (k == 96 && r == 3 && z == 7) {
      if (failed_block_id == 0) {
        for (int id = 1; id <= 23; ++id)
          sources.push_back(id);
        sources.push_back(k + r);
      } else if (failed_block_id == 99)
        for (int id = 0; id <= 23; ++id)
          sources.push_back(id);
      else if (failed_block_id == 96)
        for (int id = 0; id <= 95; ++id)
          sources.push_back(id);
      else
        return {};
    } else if (k == 128 && r == 3 && z == 9) {
      if (failed_block_id == 131)
        for (int id = 0; id <= 24; ++id)
          sources.push_back(id);
      else if (failed_block_id == 135)
        for (int id = 50; id <= 75; ++id)
          sources.push_back(id);
      else if (failed_block_id == 128)
        for (int id = 0; id <= 127; ++id)
          sources.push_back(id);
      else
        return {};
    } else
      return {};

    const auto placement = get_alrc_block_id_to_group_id(k, r, z);
    std::vector<std::pair<int, std::vector<int>>> plan;
    for (int source : sources) {
      const int physical = placement.at(source);
      auto it =
          std::find_if(plan.begin(), plan.end(), [physical](const auto &entry) {
            return entry.first == physical;
          });
      if (it == plan.end())
        plan.push_back({physical, {source}});
      else
        it->second.push_back(source);
    }
    return plan;
  } else if (code_type == "NLRC") {
    std::vector<int> sources;
    if (k == 64 && r == 3 && z == 5) {
      if (failed_block_id == 67)
        for (int id = 0; id <= 21; ++id)
          sources.push_back(id);
      else if (failed_block_id == 71) {
        for (int id = 44; id <= 63; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {64, 65, 66});
      } else
        return {};
    } else if (k == 96 && r == 3 && z == 7) {
      if (failed_block_id == 0) {
        for (int id = 1; id <= 23; ++id)
          sources.push_back(id);
        sources.push_back(k + r);
      } else if (failed_block_id == 99)
        for (int id = 0; id <= 23; ++id)
          sources.push_back(id);
      else if (failed_block_id == 105) {
        for (int id = 74; id <= 95; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {96, 97, 98});
      } else
        return {};
    } else if (k == 128 && r == 3 && z == 9) {
      if (failed_block_id == 131)
        for (int id = 0; id <= 25; ++id)
          sources.push_back(id);
      else if (failed_block_id == 139) {
        for (int id = 104; id <= 127; ++id)
          sources.push_back(id);
        sources.insert(sources.end(), {128, 129, 130});
      } else
        return {};
    } else
      return {};
    const auto placement = get_nlrc_block_id_to_group_id(k, r, z);
    std::vector<std::pair<int, std::vector<int>>> plan;
    for (int source : sources) {
      const int physical = placement.at(source);
      auto it =
          std::find_if(plan.begin(), plan.end(), [physical](const auto &entry) {
            return entry.first == physical;
          });
      if (it == plan.end())
        plan.push_back({physical, {source}});
      else
        it->second.push_back(source);
    }
    return plan;
  } else
    throw std::runtime_error("unknown code type");
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_hlrc(int k, int r, int z,
                                      int failed_block_id) {
  std::vector<int> sources;
  if (k == 64 && r == 2 && z == 6) {
    if (failed_block_id == 67)
      for (int id = 16; id <= 31; ++id)
        sources.push_back(id);
    else if (failed_block_id == 66) {
      for (int id = 0; id <= 15; ++id)
        sources.push_back(id);
      sources.push_back(64);
    } else if (failed_block_id == 70) {
      for (int id = 1; id <= 15; ++id)
        sources.push_back(id);
      for (int id = 18; id <= 31; ++id)
        sources.push_back(id);
    } else
      return {};
  } else if (k == 96 && r == 2 && z == 8) {
    if (failed_block_id == 0) {
      for (int id = 1; id <= 15; ++id)
        sources.push_back(id);
      sources.insert(sources.end(), {k, k + r});
    } else if (failed_block_id == 99)
      for (int id = 16; id <= 31; ++id)
        sources.push_back(id);
    else if (failed_block_id == 98) {
      for (int id = 0; id <= 15; ++id)
        sources.push_back(id);
      sources.push_back(96);
    } else if (failed_block_id == 104) {
      for (int id = 1; id <= 15; ++id)
        sources.push_back(id);
      for (int id = 18; id <= 31; ++id)
        sources.push_back(id);
      for (int id = 34; id <= 47; ++id)
        sources.push_back(id);
    } else
      return {};
  } else if (k == 128 && r == 2 && z == 10) {
    if (failed_block_id == 131)
      for (int id = 16; id <= 31; ++id)
        sources.push_back(id);
    else if (failed_block_id == 130) {
      for (int id = 0; id <= 15; ++id)
        sources.push_back(id);
      sources.push_back(128);
    } else if (failed_block_id == 138) {
      for (int id = 1; id <= 15; ++id)
        sources.push_back(id);
      for (int id = 18; id <= 31; ++id)
        sources.push_back(id);
      for (int id = 34; id <= 47; ++id)
        sources.push_back(id);
      for (int id = 48; id <= 63; ++id)
        sources.push_back(id);
    } else
      return {};
  } else
    return {};

  const auto block_to_group = get_hlrc_block_id_to_group_id(k, r, z);
  std::vector<std::pair<int, std::vector<int>>> plan;
  for (int source : sources) {
    const int group = block_to_group.at(source);
    auto it =
        std::find_if(plan.begin(), plan.end(), [group](const auto &entry) {
          return entry.first == group;
        });
    if (it == plan.end())
      plan.push_back({group, {source}});
    else
      it->second.push_back(source);
  }
  return plan;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_azurelrc(int k, int r, int z,
                                          int failed_block_id) {
  std::vector<std::pair<int, std::vector<int>>> recovery_group_and_block_ids;
  std::vector<int> recovery_block_ids;
  if (failed_block_id < k) {
    int local_group_id =
        get_azurelrc_block_id_to_local_group_id(k, r, z, failed_block_id);
    const auto bounds = get_azure_lrc_local_group_bounds(k, z);
    for (int i = bounds[local_group_id].first;
         i < bounds[local_group_id].second; i++) {
      if (i != failed_block_id)
        recovery_block_ids.push_back(i);
    }
    recovery_block_ids.push_back(k + r +
                                 local_group_id); // plus one local parity block
  } else if (failed_block_id < k + r) {
    // Rebuild a global parity directly from every data block. Besides matching
    // the encoder equation, this keeps the repair read set deterministic and
    // avoids depending on other global parity blocks.
    for (int i = 0; i < k; i++)
      recovery_block_ids.push_back(i);
  } else {
    int local_group_id = failed_block_id - k - r;
    const auto bounds = get_azure_lrc_local_group_bounds(k, z);
    for (int i = bounds[local_group_id].first;
         i < bounds[local_group_id].second; i++)
      recovery_block_ids.push_back(i);
  }
  std::unordered_map<int, int> block_id_to_group_id =
      get_azurelrc_block_id_to_group_id(k, r, z);
  for (size_t i = 0; i < recovery_block_ids.size(); i++) {
    int gid = block_id_to_group_id[recovery_block_ids[i]];
    auto it = std::find_if(recovery_group_and_block_ids.begin(),
                           recovery_group_and_block_ids.end(),
                           [gid](const std::pair<int, std::vector<int>> &p) {
                             return p.first == gid;
                           });
    if (it == recovery_group_and_block_ids.end())
      recovery_group_and_block_ids.push_back({gid, {recovery_block_ids[i]}});
    else
      it->second.push_back(recovery_block_ids[i]);
  }
  return recovery_group_and_block_ids;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_lotuslrc(int k, int r, int z,
                                          int failed_block_id) {
  std::vector<std::pair<int, std::vector<int>>> recovery_group_and_block_ids;
  int local_group_id =
      get_lotuslrc_block_id_to_local_group_id(k, r, z, failed_block_id);
  std::vector<int> group_num_per_local_group =
      get_lotuslrc_group_num_per_local_group(k, r, z);
  std::vector<int> group_ids;
  int start_group_id =
      std::accumulate(group_num_per_local_group.begin(),
                      group_num_per_local_group.begin() + local_group_id, 0);
  for (size_t i = 0; i < (size_t)group_num_per_local_group[local_group_id];
       i++) {
    group_ids.push_back((int)(start_group_id + i));
  }
  std::unordered_map<int, std::vector<int>> group_id_to_block_ids =
      get_lotuslrc_group_id_to_block_ids(k, r, z);
  for (size_t i = 0; i < group_ids.size(); i++) {
    recovery_group_and_block_ids.push_back(
        {group_ids[i], group_id_to_block_ids[group_ids[i]]});
  }
  // remove the failed block
  for (size_t i = 0; i < recovery_group_and_block_ids.size(); i++) {
    for (size_t j = 0; j < recovery_group_and_block_ids[i].second.size(); j++) {
      if (recovery_group_and_block_ids[i].second[j] == failed_block_id)
        recovery_group_and_block_ids[i].second.erase(
            recovery_group_and_block_ids[i].second.begin() + (std::ptrdiff_t)j);
    }
  }
  // remove one the last block of the last group because lotuslrc has two local
  // parity blocks, if the last group is empty, remove the group
  if (recovery_group_and_block_ids.size() > 0) {
    if (recovery_group_and_block_ids[recovery_group_and_block_ids.size() - 1]
            .second.size() > 0)
      recovery_group_and_block_ids[recovery_group_and_block_ids.size() - 1]
          .second.pop_back();
    if (recovery_group_and_block_ids[recovery_group_and_block_ids.size() - 1]
            .second.size() == 0)
      recovery_group_and_block_ids.erase(
          recovery_group_and_block_ids.begin() +
          (std::ptrdiff_t)recovery_group_and_block_ids.size() - 1);
  }
  return recovery_group_and_block_ids;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_lotuslrc_2block_recovery(
    int k, int r, int z, int failed_block_id0, int failed_block_id1) {
  std::vector<std::pair<int, std::vector<int>>> recovery_group_and_block_ids;
  int local_group_id =
      get_lotuslrc_block_id_to_local_group_id(k, r, z, failed_block_id0);
  int local_group_id1 =
      get_lotuslrc_block_id_to_local_group_id(k, r, z, failed_block_id1);
  if (local_group_id != local_group_id1) {
    throw std::runtime_error("failed blocks are not in the same local group");
  }
  std::vector<int> group_num_per_local_group =
      get_lotuslrc_group_num_per_local_group(k, r, z);
  std::vector<int> group_ids;
  int start_group_id =
      std::accumulate(group_num_per_local_group.begin(),
                      group_num_per_local_group.begin() + local_group_id, 0);
  for (size_t i = 0; i < (size_t)group_num_per_local_group[local_group_id];
       i++) {
    group_ids.push_back((int)(start_group_id + i));
  }
  std::unordered_map<int, std::vector<int>> group_id_to_block_ids =
      get_lotuslrc_group_id_to_block_ids(k, r, z);
  for (size_t i = 0; i < group_ids.size(); i++) {
    recovery_group_and_block_ids.push_back(
        {group_ids[i], group_id_to_block_ids[group_ids[i]]});
  }
  // remove the failed block, if the failed block is the last block of the
  // group, remove the group
  for (size_t i = 0; i < recovery_group_and_block_ids.size(); i++) {
    for (size_t j = 0; j < recovery_group_and_block_ids[i].second.size(); j++) {
      if (recovery_group_and_block_ids[i].second[j] == failed_block_id0 ||
          recovery_group_and_block_ids[i].second[j] == failed_block_id1)
        recovery_group_and_block_ids[i].second.erase(
            recovery_group_and_block_ids[i].second.begin() + (std::ptrdiff_t)j);
    }
    if (recovery_group_and_block_ids[i].second.size() == 0)
      recovery_group_and_block_ids.erase(recovery_group_and_block_ids.begin() +
                                         (std::ptrdiff_t)i);
  }
  return recovery_group_and_block_ids;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_optimal_lrc(int k, int r, int z,
                                             int failed_block_id) {
  std::vector<std::pair<int, std::vector<int>>> recovery_group_and_block_ids;
  std::vector<int> recovery_block_ids;
  if (failed_block_id < k) {
    const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
    int local_group_id =
        get_optimal_lrc_block_id_to_local_group_id(k, r, z, failed_block_id);
    for (int i = bounds[local_group_id].first;
         i < bounds[local_group_id].second; i++) {
      if (i != failed_block_id)
        recovery_block_ids.push_back(i);
    }
    recovery_block_ids.push_back(k + r +
                                 local_group_id); // plus one local parity block
    for (int i = k; i < k + r; i++) {
      recovery_block_ids.push_back(
          i); // optimal lrc need global parity blocks for local group recovery
    }
  } else if (failed_block_id < k + r) {
    // use the first local group for recovery
    const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
    for (int i = bounds[0].first; i < bounds[0].second; i++) {
      recovery_block_ids.push_back(i);
    }
    recovery_block_ids.push_back(k + r); // plus one local parity block
    for (int i = k; i < k + r; i++) {
      if (i != failed_block_id)
        recovery_block_ids.push_back(i); // optimal lrc need global parity
                                         // blocks for local group recovery
    }
  } else {
    int local_group_id = failed_block_id - k - r;
    const auto bounds = get_optimal_lrc_local_group_bounds(k, z);
    for (int i = bounds[local_group_id].first;
         i < bounds[local_group_id].second; i++) {
      if (i != failed_block_id)
        recovery_block_ids.push_back(i);
    }
    for (int i = k; i < k + r; i++) {
      recovery_block_ids.push_back(
          i); // optimal lrc need global parity blocks for local group recovery
    }
  }
  std::unordered_map<int, int> block_id_to_group_id =
      get_optimal_lrc_block_id_to_group_id(k, r, z);
  for (size_t i = 0; i < recovery_block_ids.size(); i++) {
    int gid = block_id_to_group_id[recovery_block_ids[i]];
    auto it = std::find_if(recovery_group_and_block_ids.begin(),
                           recovery_group_and_block_ids.end(),
                           [gid](const std::pair<int, std::vector<int>> &p) {
                             return p.first == gid;
                           });
    if (it == recovery_group_and_block_ids.end())
      recovery_group_and_block_ids.push_back({gid, {recovery_block_ids[i]}});
    else
      it->second.push_back(recovery_block_ids[i]);
  }
  return recovery_group_and_block_ids;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_uniform_lrc(int k, int r, int z,
                                             int failed_block_id) {
  std::vector<std::pair<int, std::vector<int>>> recovery_group_and_block_ids;
  int local_group_id =
      get_uniform_lrc_block_id_to_local_group_id(k, r, z, failed_block_id);
  std::vector<int> group_num_per_local_group =
      get_uniform_lrc_group_num_per_local_group(k, r, z);
  std::vector<int> group_ids;
  int start_group_id =
      std::accumulate(group_num_per_local_group.begin(),
                      group_num_per_local_group.begin() + local_group_id, 0);
  for (size_t i = 0; i < (size_t)group_num_per_local_group[local_group_id];
       i++) {
    group_ids.push_back((int)(start_group_id + i));
  }
  std::unordered_map<int, std::vector<int>> group_id_to_block_ids =
      get_uniform_lrc_group_id_to_block_ids(k, r, z);
  for (size_t i = 0; i < group_ids.size(); i++) {
    recovery_group_and_block_ids.push_back(
        {group_ids[i], group_id_to_block_ids[group_ids[i]]});
  }
  // remove the failed block, if the failed block is the last block of the
  // group, remove the group
  for (size_t i = 0; i < recovery_group_and_block_ids.size(); i++) {
    for (size_t j = 0; j < recovery_group_and_block_ids[i].second.size(); j++) {
      if (recovery_group_and_block_ids[i].second[j] == failed_block_id)
        recovery_group_and_block_ids[i].second.erase(
            recovery_group_and_block_ids[i].second.begin() + (std::ptrdiff_t)j);
      if (recovery_group_and_block_ids[i].second.size() == 0)
        recovery_group_and_block_ids.erase(
            recovery_group_and_block_ids.begin() + (std::ptrdiff_t)i);
    }
  }
  return recovery_group_and_block_ids;
}

std::vector<std::pair<int, std::vector<int>>>
get_recovery_group_and_block_ids_unilrc(int k, int r, int z,
                                        int failed_block_id) {
  return {{0, {failed_block_id}}}; // TODO
}

} // namespace ECProject
