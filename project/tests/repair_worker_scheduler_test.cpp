#include "repair_worker_scheduler.h"
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace ECProject::RepairBoost;
namespace {
void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}
template <class E, class F> void throws(F f, const char *message) {
  try {
    f();
  } catch (const E &) {
    return;
  }
  throw std::runtime_error(message);
}
bool same(const SchedulingResult &a, const SchedulingResult &b) {
  if (a.assignments.size() != b.assignments.size() ||
      a.node_loads.size() != b.node_loads.size())
    return false;
  for (size_t i = 0; i < a.assignments.size(); ++i) {
    const auto &x = a.assignments[i];
    const auto &y = b.assignments[i];
    if (x.task_id != y.task_id || x.stripe_id != y.stripe_id ||
        x.failed_block_id != y.failed_block_id ||
        x.worker_node_id != y.worker_node_id)
      return false;
  }
  for (const auto &[n, x] : a.node_loads) {
    auto i = b.node_loads.find(n);
    if (i == b.node_loads.end() || x.upload_bytes != i->second.upload_bytes ||
        x.download_bytes != i->second.download_bytes ||
        x.assigned_tasks != i->second.assigned_tasks)
      return false;
  }
  return true;
}
void basic() {
  std::vector<RepairTask> tasks{{1, 10, 2, {1, 2}}, {2, 11, 3, {2, 3}}};
  auto a = assign_repair_workers(tasks, 9, {9, 3, 2, 1}, 64),
       b = assign_repair_workers(tasks, 9, {1, 2, 3, 9}, 64);
  check(same(a, b), "not deterministic");
  for (auto &x : a.assignments)
    check(x.worker_node_id != 9, "selected failed node");
  auto l = assign_repair_workers({{3, 0, 0, {2, 2, 3}}}, 8, {2, 3}, 100);
  check(l.assignments[0].worker_node_id == 2, "locality failed");
  check(l.node_loads.at(2).download_bytes == 100, "local source charged");
}
void balance_and_duplicates() {
  std::vector<RepairTask> tasks;
  for (uint64_t i = 0; i < 6; ++i)
    tasks.push_back({i, (int)i, 0, {10}});
  auto r = assign_repair_workers(tasks, 99, {1, 2, 3}, 10);
  for (int n : {1, 2, 3}) {
    check(r.node_loads.at(n).assigned_tasks == 2, "not balanced");
    check(r.node_loads.at(n).download_bytes == 20,
          "maximum worker load not balanced");
  }
  auto d = assign_repair_workers({{9, 0, 0, {4, 4, 4}}}, 9, {1, 2}, 7);
  int w = d.assignments[0].worker_node_id;
  check(d.node_loads.at(4).upload_bytes == 21 &&
            d.node_loads.at(w).download_bytes == 21,
        "duplicate sources undercounted");
  check(d.node_loads.at(w).upload_bytes == 7 &&
            d.node_loads.at(9).download_bytes == 7,
        "final transfer wrong");
}
void invalid() {
  throws<std::invalid_argument>([] { assign_repair_workers({}, 1, {}, 1); },
                                "empty accepted");
  throws<std::invalid_argument>([] { assign_repair_workers({}, 1, {1}, 1); },
                                "failed-only accepted");
  throws<std::invalid_argument>([] { assign_repair_workers({}, 1, {2}, 0); },
                                "zero size accepted");
  throws<std::invalid_argument>(
      [] {
        assign_repair_workers({}, 1, {2, 2}, 1);
      },
      "duplicate healthy accepted");
  throws<std::invalid_argument>([] { assign_repair_workers({}, 1, {-2}, 1); },
                                "negative healthy accepted");
  throws<std::invalid_argument>([] { assign_repair_workers({}, -1, {2}, 1); },
                                "negative failed accepted");
  throws<std::invalid_argument>(
      [] {
        assign_repair_workers({{1, 0, 0, {-1}}}, 9, {1}, 1);
      },
      "negative source accepted");
  throws<std::invalid_argument>(
      [] {
        assign_repair_workers({{1, 0, 0, {9}}}, 9, {1}, 1);
      },
      "failed source accepted");
  throws<std::invalid_argument>(
      [] {
        assign_repair_workers({{1, 0, 0, {2}}, {1, 1, 0, {2}}}, 9, {1}, 1);
      },
      "duplicate task accepted");
  throws<std::overflow_error>(
      [] {
        assign_repair_workers({{1, 0, 0, {2}}, {2, 1, 0, {2}}}, 9, {1},
                              std::numeric_limits<uint64_t>::max());
      },
      "overflow accepted");
}
void large() {
  constexpr int NodeCount = 106;
  constexpr int FailedNode = 105;
  constexpr uint64_t BlockSize = 16ULL * 1024 * 1024;
  std::vector<int> nodes;
  for (int i = 0; i < NodeCount; ++i)
    nodes.push_back(i);
  auto source_node = [](uint64_t value) {
    int node = static_cast<int>(value % NodeCount);
    return node == FailedNode ? 0 : node;
  };
  std::vector<RepairTask> tasks;
  for (uint64_t i = 0; i < 30; ++i)
    tasks.push_back(
        {i,
         static_cast<int>(i),
         (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
         {source_node(i * 5), source_node(i * 5 + 1), source_node(i * 5 + 2)}});
  auto a = assign_repair_workers(tasks, FailedNode, nodes, BlockSize),
       b = assign_repair_workers(tasks, FailedNode, nodes, BlockSize);
  check(a.assignments.size() == 30 && same(a, b), "large scenario failed");
  check(a.node_loads.at(FailedNode).download_bytes == 30 * BlockSize,
        "failed node download total wrong");
  for (size_t i = 0; i < a.assignments.size(); ++i) {
    const auto &assignment = a.assignments[i];
    check(assignment.worker_node_id != FailedNode, "failed selected at scale");
    check(assignment.stripe_id == static_cast<int>(i),
          "assignment stripe mismatch");
    check(assignment.failed_block_id ==
              (FailedNode - static_cast<int>(i) + NodeCount) % NodeCount,
          "assignment failed block mismatch");
  }
}
} // namespace
int main() {
  try {
    basic();
    balance_and_duplicates();
    invalid();
    large();
    std::cout << "repair_worker_scheduler_test passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
