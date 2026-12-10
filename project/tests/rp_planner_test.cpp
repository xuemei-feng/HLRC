#include "rp_planner.h"
#include "rp_transport.h"

#include <iostream>
#include <limits>
#include <stdexcept>

using namespace ECProject;
using namespace ECProject::RepairBoost;
namespace {
void check(bool c, const char *m) {
  if (!c)
    throw std::runtime_error(m);
}
template <class F> void invalid(F f, const char *m) {
  try {
    f();
  } catch (const std::invalid_argument &) {
    return;
  }
  throw std::runtime_error(m);
}
NodeRepairPlanTask task(size_t n) {
  NodeRepairPlanTask t{};
  t.failed_node_id = 9;
  t.worker_node_id = 9;
  for (size_t i = 0; i < n; ++i) {
    t.source_block_ids.push_back(20 + i);
    t.source_node_ids.push_back(30 + i);
    t.coefficients.push_back(2 + i);
  }
  return t;
}
void geometry() {
  auto t = task(3);
  auto a = build_rp_plan(t, 12, 4);
  check(a.slice_count == 3 && a.last_slice_size == 4, "divisible geometry");
  auto b = build_rp_plan(t, 13, 4);
  check(b.slice_count == 4 && b.last_slice_size == 1, "tail geometry");
  auto c = build_rp_plan(t, 3, 8);
  check(c.slice_count == 1 && c.last_slice_size == 3, "large slice geometry");
  for (size_t i = 0; i < 3; ++i)
    check(c.stages[i].stage_index == i &&
              c.stages[i].node_id == t.source_node_ids[i] &&
              c.stages[i].source_block_id == t.source_block_ids[i] &&
              c.stages[i].coefficient == t.coefficients[i],
          "stage mapping");
  auto d = build_rp_plan(t, 13, 4);
  check(d.stages[2].node_id == c.stages[2].node_id, "nondeterministic");
}
void invalids() {
  invalid([] { build_rp_plan(task(1), 0, 1); }, "zero block");
  invalid([] { build_rp_plan(task(1), 1, 0); }, "zero slice");
  invalid([] { build_rp_plan(task(1), 1, kRpMaxSliceSize + 1); },
          "large slice");
  invalid([] { build_rp_plan(task(0), 1, 1); }, "empty");
  auto t = task(2);
  t.source_node_ids.pop_back();
  invalid([&] { build_rp_plan(t, 1, 1); }, "length");
  t = task(2);
  t.failed_node_id = -1;
  invalid([&] { build_rp_plan(t, 1, 1); }, "destination");
  t = task(2);
  t.worker_node_id = 8;
  invalid([&] { build_rp_plan(t, 1, 1); }, "worker");
  t = task(2);
  t.source_block_ids[0] = -1;
  invalid([&] { build_rp_plan(t, 1, 1); }, "block");
  t = task(2);
  t.source_node_ids[0] = -1;
  invalid([&] { build_rp_plan(t, 1, 1); }, "node");
  t = task(2);
  t.source_node_ids[0] = 9;
  invalid([&] { build_rp_plan(t, 1, 1); }, "failed source");
  t = task(2);
  t.source_block_ids[1] = t.source_block_ids[0];
  invalid([&] { build_rp_plan(t, 1, 1); }, "duplicate block");
  t = task(2);
  t.source_node_ids[1] = t.source_node_ids[0];
  invalid([&] { build_rp_plan(t, 1, 1); }, "duplicate node");
  t = task(2);
  t.coefficients[0] = 0;
  invalid([&] { build_rp_plan(t, 1, 1); }, "coefficient");
  invalid(
      [] {
        build_rp_plan(task(1),
                      uint64_t(std::numeric_limits<uint32_t>::max()) + 1, 1);
      },
      "count overflow");
}
} // namespace
int main() {
  try {
    geometry();
    invalids();
    std::cout << "rp_planner_test passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
  }
}
