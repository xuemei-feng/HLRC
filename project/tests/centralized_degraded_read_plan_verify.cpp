#include "encoder.h"

#include <algorithm>
#include <iostream>
#include <random>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace {

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

void verify_case(const std::vector<int> &failed,
                 const std::vector<std::vector<unsigned char>> &blocks,
                 int k, int r, int z, int block_size) {
  std::vector<int> sources;
  std::vector<unsigned char> coefficients;
  if (failed.size() == 1) {
    ECProject::SingleBlockRecoveryPlan plan;
    require(ECProject::get_min_single_block_recovery_plan(
                k, r, z, "AzureLRC", failed[0], failed, plan),
            "single local recovery plan failed");
    sources = plan.source_block_ids;
    coefficients = plan.coefficients;
  } else {
    int rows = 0;
    int cols = 0;
    require(ECProject::get_global_decode_plan(
                k, r, z, "AzureLRC", failed, sources, nullptr, nullptr,
                rows, cols, &failed),
            "joint global source plan failed");
    std::vector<int> projected_sources;
    coefficients.resize(failed.size() * sources.size());
    require(ECProject::get_global_decode_plan(
                k, r, z, "AzureLRC", failed, projected_sources, &sources,
                coefficients.data(), rows, cols, &failed),
            "joint global coefficient projection failed");
    require(rows == static_cast<int>(failed.size()) &&
                cols == static_cast<int>(sources.size()),
            "joint global matrix dimensions mismatch");
  }

  const std::unordered_set<int> unique_sources(sources.begin(), sources.end());
  require(unique_sources.size() == sources.size(), "helper source is duplicated");
  for (int source : sources)
    require(std::find(failed.begin(), failed.end(), source) == failed.end(),
            "failed block appears in helper sources");
  require(coefficients.size() == failed.size() * sources.size(),
          "coefficient matrix size mismatch");

  for (size_t row = 0; row < failed.size(); ++row) {
    std::vector<unsigned char> recovered(static_cast<size_t>(block_size), 0);
    for (size_t column = 0; column < sources.size(); ++column)
      for (int byte = 0; byte < block_size; ++byte)
        recovered[static_cast<size_t>(byte)] ^= ECProject::gf_mul(
            coefficients[row * sources.size() + column],
            blocks[static_cast<size_t>(sources[column])]
                  [static_cast<size_t>(byte)]);
    require(recovered == blocks[static_cast<size_t>(failed[row])],
            "reconstructed bytes mismatch");
  }
  std::cout << "failures=" << failed.size() << " unique_helpers="
            << sources.size() << " OK" << std::endl;
}

} // namespace

int main() {
  try {
    constexpr int k = 96;
    constexpr int r = 3;
    constexpr int z = 4;
    constexpr int block_size = 4096;
    std::vector<std::vector<unsigned char>> blocks(
        k + r + z, std::vector<unsigned char>(block_size));
    std::mt19937 generator(0x44305244u);
    std::uniform_int_distribution<int> distribution(0, 255);
    for (int id = 0; id < k; ++id)
      for (auto &value : blocks[static_cast<size_t>(id)])
        value = static_cast<unsigned char>(distribution(generator));

    std::vector<unsigned char *> data(k);
    std::vector<unsigned char *> parity(r + z);
    for (int id = 0; id < k; ++id)
      data[static_cast<size_t>(id)] = blocks[static_cast<size_t>(id)].data();
    for (int id = 0; id < r + z; ++id)
      parity[static_cast<size_t>(id)] =
          blocks[static_cast<size_t>(k + id)].data();
    ECProject::encode_azure_lrc(k, r, z, data.data(), parity.data(),
                                block_size);

    verify_case({0}, blocks, k, r, z, block_size);
    verify_case({0, 1}, blocks, k, r, z, block_size);
    verify_case({0, 1, 2}, blocks, k, r, z, block_size);
    verify_case({0, 1, 2, 3}, blocks, k, r, z, block_size);
    std::cout << "Centralized degraded-read plans passed" << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Centralized degraded-read plan verification failed: "
              << error.what() << std::endl;
    return 1;
  }
}
