#include "ppr_coordinator_executor.h"
#include <algorithm>
#include <condition_variable>
#include <iostream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <tuple>
#include <vector>
using namespace ECProject::RepairBoost;
namespace {
void require(bool v, const char *m) {
  if (!v)
    throw std::runtime_error(m);
}
struct Event {
  PprControlOperation op;
  int node;
  uint64_t round;
  int sender, receiver;
  size_t begin, end;
};
struct Fake {
  int fail_prepare = -1, fail_round = -1;
  std::mutex mu;
  std::condition_variable cv;
  size_t clock = 0;
  std::set<std::tuple<uint64_t, int, int>> reduces, forwards;
  std::vector<Event> events;
  PprControlResult call(int node, const PprControlCommand &c) {
    auto key = std::make_tuple(c.round, c.sender_node_id, c.receiver_node_id);
    std::unique_lock<std::mutex> l(mu);
    if (c.operation == PprControlOperation::Forward)
      cv.wait(l, [&] { return reduces.count(key); });
    events.push_back({c.operation, node, c.round, c.sender_node_id,
                      c.receiver_node_id, ++clock, 0});
    size_t i = events.size() - 1;
    if (c.operation == PprControlOperation::Reduce) {
      reduces.insert(key);
      cv.notify_all();
      cv.wait(l, [&] { return forwards.count(key); });
    } else if (c.operation == PprControlOperation::Forward) {
      forwards.insert(key);
      cv.notify_all();
    }
    events[i].end = ++clock;
    if (c.operation == PprControlOperation::PrepareLeaf && node == fail_prepare)
      return {false, "prepare"};
    if (c.operation == PprControlOperation::Forward &&
        (int)c.round == fail_round)
      return {false, "round"};
    return {true, {}};
  }
  std::vector<Event> copy() {
    std::lock_guard<std::mutex> l(mu);
    return events;
  }
};
NodeRepairPlanTask task() {
  return {0, 7, 9, 4, 4, 10, {1, 2, 3, 4}, {0, 1, 2, 3}, {1, 1, 1, 1}};
}
std::map<int, PprNodeEndpoint> nodes() {
  std::map<int, PprNodeEndpoint> n;
  for (int i = 0; i < 5; ++i)
    n[i] = {"127.0.0.1", 1000 + i};
  return n;
}
std::map<int, PprBlockMetadata> blocks() {
  std::map<int, PprBlockMetadata> b;
  for (int i = 1; i <= 4; ++i)
    b[i] = {"s", 8};
  b[9] = {"f", 8};
  return b;
}
void cleanup(const std::vector<Event> &e, PprControlOperation yes,
             PprControlOperation no) {
  std::map<int, int> count;
  for (auto &x : e) {
    if (x.op == yes)
      ++count[x.node];
    require(x.op != no, "forbidden cleanup");
  }
  for (int i = 0; i < 5; ++i)
    require(count[i] == 1, "cleanup count");
}
void barriers(const std::vector<Event> &e) {
  size_t prep = 0, transfer = SIZE_MAX;
  std::map<uint64_t, size_t> first, last;
  for (auto &x : e) {
    if (x.op == PprControlOperation::PrepareLeaf)
      prep = std::max(prep, x.end);
    if (x.op == PprControlOperation::Forward ||
        x.op == PprControlOperation::Reduce) {
      transfer = std::min(transfer, x.begin);
      if (!first.count(x.round))
        first[x.round] = x.begin;
      first[x.round] = std::min(first[x.round], x.begin);
      last[x.round] = std::max(last[x.round], x.end);
    }
  }
  require(prep < transfer, "prepare barrier");
  for (size_t r = 1; r < first.size(); ++r)
    require(last[r - 1] < first[r], "round barrier");
}
} // namespace
int main() {
  try {
    {
      Fake f;
      auto r = execute_ppr_single_block_task(
          task(), 1, nodes(), blocks(),
          [&](int n, const auto &c) { return f.call(n, c); });
      require(r.success, "success failed");
      auto e = f.copy();
      barriers(e);
      cleanup(e, PprControlOperation::Clear, PprControlOperation::Abort);
    }
    {
      Fake f;
      f.fail_prepare = 2;
      auto r = execute_ppr_single_block_task(
          task(), 2, nodes(), blocks(),
          [&](int n, const auto &c) { return f.call(n, c); });
      require(!r.success, "prepare succeeded");
      auto e = f.copy();
      cleanup(e, PprControlOperation::Abort, PprControlOperation::Clear);
      require(std::none_of(e.begin(), e.end(),
                           [](auto &x) {
                             return x.op == PprControlOperation::Forward ||
                                    x.op == PprControlOperation::Finalize;
                           }),
              "prepare advanced");
    }
    {
      Fake f;
      f.fail_round = 1;
      auto r = execute_ppr_single_block_task(
          task(), 3, nodes(), blocks(),
          [&](int n, const auto &c) { return f.call(n, c); });
      require(!r.success, "round succeeded");
      auto e = f.copy();
      barriers(e);
      cleanup(e, PprControlOperation::Abort, PprControlOperation::Clear);
      size_t done = 0, abort = SIZE_MAX;
      for (auto &x : e) {
        if ((x.op == PprControlOperation::Forward ||
             x.op == PprControlOperation::Reduce) &&
            x.round == 1)
          done = std::max(done, x.end);
        if (x.op == PprControlOperation::Abort)
          abort = std::min(abort, x.begin);
        require(!(x.op == PprControlOperation::Finalize), "finalized failure");
        require(!(x.round > 1 && (x.op == PprControlOperation::Forward ||
                                  x.op == PprControlOperation::Reduce)),
                "later round");
      }
      require(done < abort, "abort before convergence");
    }
    std::cout << "passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
