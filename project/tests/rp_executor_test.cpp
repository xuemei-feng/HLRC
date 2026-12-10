#include "encoder.h"
#include "rp_executor.h"
#include "rp_planner.h"

#include <iostream>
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
  t.failed_node_id = 99;
  t.worker_node_id = 99;
  for (size_t i = 0; i < n; ++i) {
    t.source_block_ids.push_back(i);
    t.source_node_ids.push_back(10 + i);
    t.coefficients.push_back(2 + i * 17);
  }
  return t;
}
void run(size_t n, uint64_t size, uint32_t slice) {
  auto t = task(n);
  auto p = build_rp_plan(t, size, slice);
  std::vector<std::vector<uint8_t>> blocks(n, std::vector<uint8_t>(size));
  for (size_t s = 0; s < n; ++s)
    for (size_t i = 0; i < size; ++i)
      blocks[s][i] = (s * 71 + i * 29 + 3) % 256;
  std::vector<uint8_t> expected(size);
  for (size_t s = 0; s < n; ++s)
    for (size_t i = 0; i < size; ++i)
      expected[i] ^= gf_mul(t.coefficients[s], blocks[s][i]);
  check(ExecuteRpPlan(p, blocks) == expected, "oracle mismatch");
}
void errors() {
  auto p = build_rp_plan(task(2), 9, 4);
  std::vector<std::vector<uint8_t>> b(2, std::vector<uint8_t>(9));
  auto short_count = b;
  short_count.pop_back();
  invalid([&] { ExecuteRpPlan(p, short_count); }, "count");
  b[0].pop_back();
  invalid([&] { ExecuteRpPlan(p, b); }, "size");
}
} // namespace
int main() {
  try {
    run(1, 8, 4);
    run(2, 11, 4);
    run(5, 17, 6);
    run(3, 3, 8);
    errors();
    std::cout << "rp_executor_test passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
  }
}
