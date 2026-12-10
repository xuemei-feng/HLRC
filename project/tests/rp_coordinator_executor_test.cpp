#include "rp_coordinator_executor.h"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace ECProject::RepairBoost;
int main() {
  try {
    NodeRepairPlanTask t{
        0, 7, 9, 4, 4, 10, {1, 2, 3, 4}, {0, 1, 2, 3}, {2, 3, 4, 5}};
    std::map<int, PprNodeEndpoint> n;
    for (int i = 0; i < 5; ++i)
      n[i] = {"127.0.0.1", 1000 + i, "127.0.0.1", 2000 + i};
    std::map<int, PprBlockMetadata> b;
    for (int i = 1; i <= 4; ++i)
      b[i] = {"s" + std::to_string(i), 257};
    b[9] = {"f", 257};
    std::vector<std::pair<int, RpControlCommand>> e;
    auto r = execute_rp_single_block_task(
        t, 11, 12, n, b, 32, [&](int x, const RpControlCommand &c) {
          e.push_back({x, c});
          return RpControlResult{true, {}};
        });
    if (!r.success)
      throw std::runtime_error(r.error);
    if (e.front().second.operation != RpControlOperation::PrepareTarget)
      throw std::runtime_error("target not first");
    if (e[1].second.stage_index != 3 || e[4].second.stage_index != 0 ||
        e[5].second.operation != RpControlOperation::Start)
      throw std::runtime_error("prepare order");
    for (auto &x : e)
      if (x.second.operation == RpControlOperation::PrepareStage &&
          x.second.task_id == 0)
        throw std::runtime_error("zero wire task");
    if (e.front().second.slice_size != 32 ||
        e.front().second.slice_count != 9)
      throw std::runtime_error("32-byte slice shape");
    e.clear();
    r = execute_rp_single_block_task(
        t, 11, 12, n, b, 64, [&](int x, const RpControlCommand &c) {
          e.push_back({x, c});
          return RpControlResult{true, {}};
        });
    if (!r.success || e.front().second.slice_size != 64 ||
        e.front().second.slice_count != 5)
      throw std::runtime_error("64-byte slice shape");
    std::cout << "passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
