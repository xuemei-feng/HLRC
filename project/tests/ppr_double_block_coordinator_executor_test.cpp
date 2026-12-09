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
#include <type_traits>
#include <vector>

using namespace ECProject::RepairBoost;

static_assert(
    !std::is_same<PprControlCommand, DoubleBlockPprControlCommand>::value,
    "single and double commands must remain distinct");
static_assert(
    !std::is_same<PprControlInvoker, DoubleBlockPprControlInvoker>::value,
    "single and double invokers must remain distinct");

namespace {

void Require(bool value, const std::string &message) {
  if (!value)
    throw std::runtime_error(message);
}

struct SingleEvent {
  PprControlOperation operation;
  uint64_t task_id;
  int node_id;
  int source_block_id;
  std::string source_key;
  size_t begin;
  size_t end;
};

class SingleFake {
public:
  uint64_t failing_task_id = 0;
  PprControlOperation failing_operation = PprControlOperation::PrepareLeaf;

  PprControlResult Call(int node_id, const PprControlCommand &command) {
    std::unique_lock<std::mutex> lock(mutex_);
    const size_t event_index = events_.size();
    events_.push_back({command.operation, command.task_id, node_id,
                       command.source_block_id, command.source_key, ++clock_,
                       0});

    if (command.operation == PprControlOperation::PrepareLeaf) {
      active_prepare_tasks_.insert(command.task_id);
      max_concurrent_tasks_ =
          std::max(max_concurrent_tasks_, active_prepare_tasks_.size());
      prepare_entered_.notify_all();
      prepare_entered_.wait_for(lock, std::chrono::milliseconds(100), [&] {
        return active_prepare_tasks_.size() >= 2;
      });
      active_prepare_tasks_.erase(command.task_id);
    }

    const bool should_fail = command.task_id == failing_task_id &&
                             command.operation == failing_operation;
    events_[event_index].end = ++clock_;
    return should_fail ? PprControlResult{false, "injected single failure"}
                       : PprControlResult{true, {}};
  }

  std::vector<SingleEvent> Events() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
  }

  size_t MaxConcurrentTasks() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return max_concurrent_tasks_;
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable prepare_entered_;
  std::set<uint64_t> active_prepare_tasks_;
  std::vector<SingleEvent> events_;
  size_t max_concurrent_tasks_ = 0;
  size_t clock_ = 0;
};

struct DoubleEvent {
  DoubleBlockPprControlCommand command;
  int node_id;
  size_t begin;
  size_t end;
};

class DoubleFake {
public:
  std::optional<DoubleBlockPprControlOperation> failing_operation;
  std::optional<uint64_t> failing_round;

  PprControlResult Call(int node_id,
                        const DoubleBlockPprControlCommand &command) {
    const auto transfer_key = std::make_tuple(
        command.round, command.sender_node_id, command.receiver_node_id);
    std::unique_lock<std::mutex> lock(mutex_);
    if (command.operation == DoubleBlockPprControlOperation::Forward) {
      transfer_progress_.wait(
          lock, [&] { return reduce_entered_.count(transfer_key); });
    }

    const size_t event_index = events_.size();
    events_.push_back({command, node_id, ++clock_, 0});
    if (command.operation == DoubleBlockPprControlOperation::Reduce) {
      reduce_entered_.insert(transfer_key);
      transfer_progress_.notify_all();
      transfer_progress_.wait(
          lock, [&] { return forward_entered_.count(transfer_key); });
    } else if (command.operation == DoubleBlockPprControlOperation::Forward) {
      forward_entered_.insert(transfer_key);
      transfer_progress_.notify_all();
    }

    const bool should_fail =
        failing_operation && command.operation == *failing_operation &&
        (!failing_round || command.round == *failing_round);
    events_[event_index].end = ++clock_;
    return should_fail ? PprControlResult{false, "injected double failure"}
                       : PprControlResult{true, {}};
  }

  std::vector<DoubleEvent> Events() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
  }

private:
  mutable std::mutex mutex_;
  std::condition_variable transfer_progress_;
  std::set<std::tuple<uint64_t, int, int>> reduce_entered_;
  std::set<std::tuple<uint64_t, int, int>> forward_entered_;
  std::vector<DoubleEvent> events_;
  size_t clock_ = 0;
};

std::map<int, PprNodeEndpoint> MakeNodes() {
  std::map<int, PprNodeEndpoint> nodes;
  for (int node_id = 0; node_id < 10; ++node_id) {
    nodes[node_id] = {"proxy-" + std::to_string(node_id), 1000 + node_id,
                      "data-" + std::to_string(node_id), 2000 + node_id};
  }
  return nodes;
}

std::map<int, PprBlockMetadata> MakeBlocks() {
  std::map<int, PprBlockMetadata> blocks;
  for (int block_id = 0; block_id < 20; ++block_id)
    blocks[block_id] = {"block-" + std::to_string(block_id), 8};
  return blocks;
}

DoubleBlockPprSingleOutputEquation
MakeSingleEquation(int failed_block_id, int owner_node_id,
                   std::vector<int> source_blocks,
                   std::vector<int> source_nodes) {
  return {3,
          failed_block_id,
          owner_node_id,
          std::move(source_blocks),
          std::move(source_nodes),
          std::vector<unsigned char>(4, 1),
          8};
}

DoubleBlockPprSharedEquation MakeSharedEquation() {
  return {3,
          {{8, 9}},
          {{8, 9}},
          {0, 1, 2, 3, 4, 5},
          {0, 1, 2, 3, 4, 5},
          {1, 2, 3, 4, 5, 6, 11, 12, 13, 14, 15, 16},
          8};
}

PprExecutionResult
Execute(const DoubleBlockPprPlan &plan, uint64_t session_id,
        uint64_t base_task_id, const std::map<int, PprNodeEndpoint> &nodes,
        const std::map<int, PprBlockMetadata> &blocks, SingleFake &single,
        DoubleFake &dual,
        std::chrono::milliseconds timeout = std::chrono::seconds(1)) {
  return execute_ppr_double_block_plan(
      plan, session_id, base_task_id, nodes, blocks,
      [&](int node_id, const PprControlCommand &command) {
        return single.Call(node_id, command);
      },
      [&](int node_id, const DoubleBlockPprControlCommand &command) {
        return dual.Call(node_id, command);
      },
      timeout);
}

size_t CountSingle(const std::vector<SingleEvent> &events, uint64_t task_id,
                   PprControlOperation operation) {
  return std::count_if(events.begin(), events.end(), [&](const auto &event) {
    return event.task_id == task_id && event.operation == operation;
  });
}

size_t CountDouble(const std::vector<DoubleEvent> &events,
                   DoubleBlockPprControlOperation operation) {
  return std::count_if(events.begin(), events.end(), [&](const auto &event) {
    return event.command.operation == operation;
  });
}

void TestIndependentParallelSuccessAndFailure() {
  const auto plan = DoubleBlockPprPlan::Independent({{
      MakeSingleEquation(8, 8, {0, 1, 2, 3}, {0, 1, 2, 3}),
      MakeSingleEquation(9, 9, {4, 5, 6, 7}, {4, 5, 6, 7}),
  }});
  const auto nodes = MakeNodes();
  const auto blocks = MakeBlocks();

  {
    SingleFake single;
    DoubleFake dual;
    const auto result = Execute(plan, 1, 10, nodes, blocks, single, dual);
    Require(result.success, "independent success failed");
    Require(single.MaxConcurrentTasks() >= 2,
            "independent tasks did not overlap");
    const auto events = single.Events();
    Require(CountSingle(events, 11, PprControlOperation::Finalize) == 1 &&
                CountSingle(events, 12, PprControlOperation::Finalize) == 1,
            "independent outputs did not finalize under distinct task IDs");
    Require(CountSingle(events, 11, PprControlOperation::Clear) > 0 &&
                CountSingle(events, 12, PprControlOperation::Clear) > 0,
            "independent success did not clear both task namespaces");
  }

  {
    SingleFake single;
    single.failing_task_id = 11;
    DoubleFake dual;
    const auto result = Execute(plan, 2, 10, nodes, blocks, single, dual);
    Require(!result.success &&
                result.error.find("output 0") != std::string::npos,
            "independent failure lacks output index context");
    const auto events = single.Events();
    Require(CountSingle(events, 11, PprControlOperation::Abort) > 0,
            "failed independent task did not abort");
    Require(
        CountSingle(events, 12, PprControlOperation::Finalize) == 1 &&
            CountSingle(events, 12, PprControlOperation::Clear) > 0,
        "outer executor returned before successful sibling completed cleanup");
  }
}

void TestSequentialOrderingAndRecoveredSource() {
  const auto first = MakeSingleEquation(8, 8, {0, 1, 2, 3}, {0, 1, 2, 3});
  const auto second = MakeSingleEquation(9, 9, {8, 4, 5, 6}, {8, 4, 5, 6});
  const auto plan = DoubleBlockPprPlan::Sequential({{first, second}});
  const auto nodes = MakeNodes();
  const auto blocks = MakeBlocks();

  {
    SingleFake single;
    DoubleFake dual;
    const auto result = Execute(plan, 3, 20, nodes, blocks, single, dual);
    Require(result.success, "sequential success failed");
    const auto events = single.Events();
    size_t last_stage0_clear = 0;
    size_t first_stage1_command = std::numeric_limits<size_t>::max();
    bool recovered_source_prepared = false;
    for (const auto &event : events) {
      if (event.task_id == 21 && event.operation == PprControlOperation::Clear)
        last_stage0_clear = std::max(last_stage0_clear, event.end);
      if (event.task_id == 22) {
        first_stage1_command = std::min(first_stage1_command, event.begin);
        recovered_source_prepared |=
            event.operation == PprControlOperation::PrepareLeaf &&
            event.node_id == 8 && event.source_block_id == 8 &&
            event.source_key == "block-8";
      }
    }
    Require(last_stage0_clear < first_stage1_command,
            "stage 1 started before every stage 0 clear completed");
    Require(recovered_source_prepared,
            "stage 1 did not prepare the stage 0 recovered block metadata");
  }

  {
    SingleFake single;
    single.failing_task_id = 21;
    DoubleFake dual;
    const auto result = Execute(plan, 4, 20, nodes, blocks, single, dual);
    Require(!result.success &&
                result.error.find("stage 0") != std::string::npos,
            "stage 0 failure lacks stage context");
    const auto events = single.Events();
    Require(std::none_of(events.begin(), events.end(),
                         [](const auto &event) { return event.task_id == 22; }),
            "stage 1 issued commands after stage 0 failure");
  }
}

void VerifySharedSuccessEvents(const DoubleBlockPprSharedEquation &equation,
                               const std::vector<DoubleEvent> &events) {
  Require(CountDouble(events, DoubleBlockPprControlOperation::PrepareLeaf) == 6,
          "shared prepare count mismatch");
  Require(CountDouble(events, DoubleBlockPprControlOperation::Finalize) == 1,
          "shared finalize count mismatch");
  Require(CountDouble(events, DoubleBlockPprControlOperation::Clear) == 7,
          "shared clear count mismatch");

  std::map<uint64_t, size_t> first_round_begin;
  std::map<uint64_t, size_t> last_round_end;
  std::set<std::tuple<uint64_t, int, int>> reduce_keys;
  for (const auto &event : events) {
    const auto &command = event.command;
    if (command.operation == DoubleBlockPprControlOperation::PrepareLeaf) {
      const auto column =
          std::find(equation.source_block_ids.begin(),
                    equation.source_block_ids.end(), command.source_block_id) -
          equation.source_block_ids.begin();
      Require(command.coefficients[0] == equation.coefficients[column] &&
                  command.coefficients[1] ==
                      equation.coefficients[equation.source_block_ids.size() +
                                            column],
              "shared row-major coefficient pair mismatch");
    }
    if (command.operation == DoubleBlockPprControlOperation::Reduce ||
        command.operation == DoubleBlockPprControlOperation::Forward) {
      first_round_begin.emplace(command.round, event.begin);
      first_round_begin[command.round] =
          std::min(first_round_begin[command.round], event.begin);
      last_round_end[command.round] =
          std::max(last_round_end[command.round], event.end);
      const auto key = std::make_tuple(command.round, command.sender_node_id,
                                       command.receiver_node_id);
      if (command.operation == DoubleBlockPprControlOperation::Reduce) {
        reduce_keys.insert(key);
      } else {
        Require(reduce_keys.count(key) != 0,
                "shared forward entered before matching reduce");
        Require(command.receiver_ip ==
                        "proxy-" + std::to_string(command.receiver_node_id) &&
                    command.receiver_port == 1000 + command.receiver_node_id,
                "shared forward did not use proxy endpoint");
      }
    }
    if (command.operation == DoubleBlockPprControlOperation::Finalize) {
      Require(command.targets[0].failed_block_id == 8 &&
                  command.targets[1].failed_block_id == 9,
              "shared finalize targets are not ordered");
      Require(command.targets[0].owner_ip == "data-8" &&
                  command.targets[0].owner_port == 2008 &&
                  command.targets[1].owner_ip == "data-9" &&
                  command.targets[1].owner_port == 2009,
              "shared finalize did not use datanode endpoints");
    }
  }
  for (size_t round = 1; round < first_round_begin.size(); ++round) {
    Require(last_round_end[round - 1] < first_round_begin[round],
            "shared next round started before prior round completed");
  }
}

void TestSharedSchedulingFailuresAndValidation() {
  const auto equation = MakeSharedEquation();
  const auto plan = DoubleBlockPprPlan::Shared(equation);
  const auto nodes = MakeNodes();
  const auto blocks = MakeBlocks();

  {
    SingleFake single;
    DoubleFake dual;
    const auto result = Execute(plan, 5, 30, nodes, blocks, single, dual);
    Require(result.success, "shared success failed");
    VerifySharedSuccessEvents(equation, dual.Events());
  }

  for (const auto failure : {DoubleBlockPprControlOperation::PrepareLeaf,
                             DoubleBlockPprControlOperation::Forward,
                             DoubleBlockPprControlOperation::Finalize}) {
    SingleFake single;
    DoubleFake dual;
    dual.failing_operation = failure;
    if (failure == DoubleBlockPprControlOperation::Forward)
      dual.failing_round = 1;
    const auto result = Execute(plan, 6, 40, nodes, blocks, single, dual);
    Require(!result.success, "shared injected failure was accepted");
    Require(CountDouble(dual.Events(), DoubleBlockPprControlOperation::Abort) ==
                7,
            "shared injected failure did not abort every participant");
  }

  {
    SingleFake single;
    DoubleFake dual;
    auto missing_node = nodes;
    missing_node.erase(2);
    const auto result =
        Execute(plan, 7, 50, missing_node, blocks, single, dual);
    Require(!result.success &&
                result.error.find("missing node") != std::string::npos,
            "shared missing node was not rejected");
    Require(dual.Events().empty(), "missing node emitted commands");
  }
  {
    SingleFake single;
    DoubleFake dual;
    auto missing_failed_metadata = blocks;
    missing_failed_metadata.erase(8);
    const auto result =
        Execute(plan, 8, 50, nodes, missing_failed_metadata, single, dual);
    Require(!result.success &&
                result.error.find("missing failed block metadata") !=
                    std::string::npos,
            "shared missing failed metadata was not rejected");
    Require(dual.Events().empty(), "missing failed metadata emitted commands");
  }
  {
    SingleFake single;
    DoubleFake dual;
    const auto result = Execute(plan, 9, 50, nodes, blocks, single, dual,
                                std::chrono::milliseconds(0));
    Require(!result.success && dual.Events().empty(),
            "shared invalid timeout was not rejected before commands");
  }
  {
    SingleFake single;
    DoubleFake dual;
    const auto result = Execute(plan, 10, std::numeric_limits<uint64_t>::max(),
                                nodes, blocks, single, dual);
    Require(!result.success && dual.Events().empty(),
            "shared task ID overflow was not rejected before commands");
  }
}

} // namespace

int main() {
  try {
    TestIndependentParallelSuccessAndFailure();
    TestSequentialOrderingAndRecoveredSource();
    TestSharedSchedulingFailuresAndValidation();
    std::cout << "passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
