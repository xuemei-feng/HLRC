#include "repair_node_planner.h"

#include "encoder.h"

#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace ECProject {
namespace RepairBoost {
namespace {

bool supported_repair_parameters(const std::string &code_type, int k, int r,
                                 int z) {
  if (code_type == "AzureLRC" || code_type == "OptimalLRC" ||
      code_type == "UniformLRC")
    return (k == 64 && r == 3 && z == 3) || (k == 96 && r == 3 && z == 4) ||
           (k == 128 && r == 3 && z == 5);
  if (code_type == "HLRC")
    return (k == 64 && r == 2 && z == 6) || (k == 96 && r == 2 && z == 8) ||
           (k == 128 && r == 2 && z == 10);
  return (k == 64 && r == 3 && z == 5) || (k == 96 && r == 3 && z == 7) ||
         (k == 128 && r == 3 && z == 9);
}

std::string stripe_context(int stripe_id) {
  return "stripe " + std::to_string(stripe_id);
}

void add_bytes(uint64_t &value, uint64_t amount) {
  if (amount > std::numeric_limits<uint64_t>::max() - value)
    throw std::overflow_error("node repair byte load overflow");
  value += amount;
}

void add_task(uint64_t &value) {
  if (value == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("node repair task load overflow");
  ++value;
}

} // namespace

NodeRepairPlan build_node_repair_plan(
    const std::string &code_type, const std::vector<StripePlacement> &stripes,
    int failed_node_id, const std::vector<int> &healthy_node_ids) {
  if (stripes.empty())
    throw std::invalid_argument("stripes must not be empty");
  if (failed_node_id < 0)
    throw std::invalid_argument("failed node must be non-negative");
  if (code_type != "OLRC" && code_type != "ALRC" && code_type != "NLRC" &&
      code_type != "AzureLRC" && code_type != "OptimalLRC" &&
      code_type != "UniformLRC" && code_type != "HLRC")
    throw std::invalid_argument("unsupported code type: " + code_type);

  std::set<int> stripe_ids;
  const uint64_t block_size = stripes.front().block_size;
  NodeRepairPlan result;
  result.tasks.reserve(stripes.size());

  std::set<int> healthy_nodes;
  for (int node_id : healthy_node_ids) {
    if (node_id < 0)
      throw std::invalid_argument("healthy node must be non-negative");
    if (!healthy_nodes.insert(node_id).second)
      throw std::invalid_argument("healthy nodes must be unique");
    result.node_loads.emplace(node_id, NodeLoad{});
  }
  result.node_loads.emplace(failed_node_id, NodeLoad{});

  for (size_t index = 0; index < stripes.size(); ++index) {
    const StripePlacement &stripe = stripes[index];
    const std::string context = stripe_context(stripe.stripe_id);
    if (!stripe_ids.insert(stripe.stripe_id).second)
      throw std::invalid_argument(context + ": duplicate stripe id");
    if (!supported_repair_parameters(code_type, stripe.k, stripe.r, stripe.z))
      throw std::invalid_argument(context + ": invalid repair code parameters");
    const int64_t block_count =
        static_cast<int64_t>(stripe.k) + stripe.r + stripe.z;
    if (block_count <= 0 ||
        block_count > static_cast<int64_t>(std::numeric_limits<int>::max()) ||
        stripe.block_to_node.size() != static_cast<size_t>(block_count))
      throw std::invalid_argument(context + ": placement size mismatch");
    if (stripe.block_size == 0)
      throw std::invalid_argument(context + ": block size must be positive");
    if (stripe.block_size != block_size)
      throw std::invalid_argument(context + ": block sizes must match");

    int failed_block_id = -1;
    int failed_block_count = 0;
    for (size_t block_id = 0; block_id < stripe.block_to_node.size();
         ++block_id) {
      const int node_id = stripe.block_to_node[block_id];
      if (node_id < 0)
        throw std::invalid_argument(context + ": node id must be non-negative");
      if (node_id == failed_node_id) {
        failed_block_id = static_cast<int>(block_id);
        ++failed_block_count;
      }
    }
    if (failed_block_count != 1)
      throw std::invalid_argument(context +
                                  ": failed node must own exactly one block");

    SingleBlockRecoveryPlan recovery;
    if (!get_min_single_block_recovery_plan(stripe.k, stripe.r, stripe.z,
                                            code_type, failed_block_id,
                                            {failed_block_id}, recovery))
      throw std::runtime_error(context +
                               ": recovery planning failed for block " +
                               std::to_string(failed_block_id));

    if (recovery.source_block_ids.size() != recovery.coefficients.size())
      throw std::runtime_error(context +
                               ": recovery source/coefficient size mismatch");
    for (unsigned char coefficient : recovery.coefficients) {
      if (coefficient == 0)
        throw std::runtime_error(context + ": recovery coefficient is zero");
    }

    std::vector<int> source_nodes;
    source_nodes.reserve(recovery.source_block_ids.size());
    for (int source_block_id : recovery.source_block_ids) {
      if (source_block_id < 0 || source_block_id >= block_count)
        throw std::runtime_error(context +
                                 ": recovery source block is invalid");
      const int source_node_id =
          stripe.block_to_node[static_cast<size_t>(source_block_id)];
      if (source_node_id == failed_node_id)
        throw std::runtime_error(context +
                                 ": recovery source maps to failed node");
      source_nodes.push_back(source_node_id);
    }

    const uint64_t task_id = static_cast<uint64_t>(index);
    if (source_nodes.empty())
      throw std::runtime_error(context +
                               ": recovery plan has no source blocks");
    for (int source_node_id : source_nodes) {
      result.node_loads.emplace(source_node_id, NodeLoad{});
      add_bytes(result.node_loads.at(source_node_id).upload_bytes, block_size);
      add_bytes(result.node_loads.at(failed_node_id).download_bytes,
                block_size);
    }
    add_task(result.node_loads.at(failed_node_id).assigned_tasks);

    result.tasks.push_back(
        {task_id, stripe.stripe_id, failed_block_id, failed_node_id,
         failed_node_id, recovery.selected_parity_block_id,
         std::move(recovery.source_block_ids), std::move(source_nodes),
         std::move(recovery.coefficients)});
  }
  return result;
}

} // namespace RepairBoost
} // namespace ECProject
