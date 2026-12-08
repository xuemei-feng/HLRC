#include "datanode.h"
#include "encoder.h"
#include "ppr_planner.h"
#include "proxy.h"

#include <asio.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <thread>
#include <unistd.h>

namespace {
using namespace ECProject;
using namespace ECProject::RepairBoost;

constexpr size_t kBlockSize = 37;

void require(bool condition, const char *message) {
  if (!condition)
    throw std::runtime_error(message);
}

struct Ports {
  int proxy;
  int datanode;
  int coordinator;
};

bool ports_free(const std::vector<int> &ports) {
  asio::io_context io;
  std::vector<std::unique_ptr<asio::ip::tcp::acceptor>> held;
  try {
    for (int port : ports) {
      auto acceptor = std::make_unique<asio::ip::tcp::acceptor>(io);
      acceptor->open(asio::ip::tcp::v4());
      acceptor->bind({asio::ip::make_address("127.0.0.1"),
                      static_cast<unsigned short>(port)});
      held.push_back(std::move(acceptor));
    }
    return true;
  } catch (...) {
    return false;
  }
}

Ports select_ports() {
  for (int attempt = 0; attempt < 500; ++attempt) {
    int seed = static_cast<int>((::getpid() + attempt) % 500);
    Ports result{25000 + seed * 10, 36000 + seed * 10, 54000 + seed};
    std::vector<int> candidates{result.coordinator};
    for (int i = 0; i < 5; ++i) {
      candidates.push_back(result.proxy + i);
      candidates.push_back(result.proxy + i + PROXY_PEER_PORT_SHIFT);
      candidates.push_back(result.datanode + i);
      candidates.push_back(result.datanode + i + DATANODE_PORT_SHIFT);
    }
    if (ports_free(candidates))
      return result;
  }
  throw std::runtime_error("no free ports");
}

void fixtures(const std::filesystem::path &dir, const Ports &ports,
              std::filesystem::path &nodes, std::filesystem::path &parameters) {
  nodes = dir / "nodes.xml";
  parameters = dir / "parameters.xml";
  std::ofstream node_stream(nodes);
  node_stream << "<nodes>\n";
  for (int i = 0; i < 5; ++i)
    node_stream << "<node id=\"" << 10 + i
                << "\" proxy=\"127.0.0.1:" << ports.proxy + i
                << "\" datanode=\"127.0.0.1:" << ports.datanode + i << "\"/>\n";
  node_stream << "</nodes>\n";
  std::ofstream config(parameters);
  config
      << "<Configuration><AlignedSize>4096</AlignedSize><UnitSize>8</UnitSize>"
      << "<BlockSize>" << kBlockSize << "</BlockSize>"
      << "<CoordinatorIP>127.0.0.1</CoordinatorIP><CoordinatorPort>"
      << ports.coordinator
      << "</CoordinatorPort><AppendMode>UNILRC_MODE</AppendMode>"
      << "<CodeType>AzureLRC</CodeType><k>1</k><r>1</r><z>1</z>"
      << "<NodeNum>5</NodeNum></Configuration>\n";
}

std::vector<uint8_t> source_data(int index) {
  std::vector<uint8_t> value(kBlockSize);
  for (size_t i = 0; i < value.size(); ++i)
    value[i] = static_cast<uint8_t>(index * 47 + i * 13 + 9);
  return value;
}

void write_file(const std::filesystem::path &path,
                const std::vector<uint8_t> &value) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char *>(value.data()), value.size());
}

std::vector<uint8_t> read_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
}

} // namespace

int main() {
  try {
    const Ports ports = select_ports();
    const auto temp = std::filesystem::temp_directory_path() /
                      ("hlrc-ppr-executor-" + std::to_string(::getpid()));
    std::filesystem::create_directories(temp);
    std::filesystem::path nodes, parameters;
    fixtures(temp, ports, nodes, parameters);
    std::vector<std::string> keys;
    std::vector<std::vector<uint8_t>> sources;
    for (int i = 0; i < 5; ++i) {
      auto storage =
          std::filesystem::path("storage") / std::to_string(ports.datanode + i);
      std::filesystem::remove_all(storage);
      std::filesystem::create_directories(storage);
      if (i < 4) {
        keys.push_back("ppr_source_" + std::to_string(::getpid()) + "_" +
                       std::to_string(i));
        sources.push_back(source_data(i));
        write_file(storage / keys.back(), sources.back());
      }
      const std::string endpoint =
          "127.0.0.1:" + std::to_string(ports.datanode + i);
      std::thread([endpoint, parameters] {
        DataNode(endpoint, parameters.string()).Run();
      }).detach();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    std::vector<std::unique_ptr<ProxyImpl>> proxies;
    auto *config = Config::getInstance(parameters.string());
    for (int i = 0; i < 5; ++i) {
      proxies.push_back(std::make_unique<ProxyImpl>(
          "127.0.0.1:" + std::to_string(ports.proxy + i), nodes.string(),
          "127.0.0.1:" + std::to_string(ports.coordinator)));
      proxies.back()->m_sys_config = config;
      proxies.back()->m_toolbox = ToolBox::getInstance();
    }
    std::vector<std::unique_ptr<grpc::Server>> control_servers;
    for (int i = 0; i < 5; ++i) {
      grpc::ServerBuilder builder;
      builder.AddListeningPort("127.0.0.1:" + std::to_string(ports.proxy + i),
                               grpc::InsecureServerCredentials());
      builder.RegisterService(proxies[i].get());
      control_servers.push_back(builder.BuildAndStart());
      require(control_servers.back() != nullptr, "control server failed");
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    NodeRepairPlanTask task{};
    task.task_id = 71;
    task.stripe_id = 19;
    task.failed_block_id = 44;
    task.failed_node_id = 14;
    task.worker_node_id = 14;
    task.selected_parity_block_id = 45;
    task.source_block_ids = {40, 41, 42, 43};
    task.source_node_ids = {10, 11, 12, 13};
    task.coefficients = {2, 7, 19, 83};
    const PprPlan plan = build_ppr_plan(task, kBlockSize);
    const uint64_t session = 9001;
    auto control_stub = proxy_proto::proxyService::NewStub(
        grpc::CreateChannel("127.0.0.1:" + std::to_string(ports.proxy),
                            grpc::InsecureChannelCredentials()));
    proxy_proto::PprControlRequest control_request;
    control_request.set_operation(proxy_proto::PREPARE_LEAF);
    control_request.set_session_id(session + 100);
    control_request.set_task_id(99);
    control_request.set_output_partial_id(1);
    control_request.set_stripe_id(99);
    control_request.set_block_size(kBlockSize);
    control_request.set_source_node_id(10);
    control_request.set_source_block_id(40);
    control_request.set_source_key(keys[0]);
    control_request.set_coefficient(2);
    proxy_proto::PprControlReply control_reply;
    grpc::ClientContext control_context;
    require(
        control_stub
                ->pprControl(&control_context, control_request, &control_reply)
                .ok() &&
            control_reply.success(),
        "real gRPC PREPARE_LEAF dispatch failed");
    for (auto operation : {proxy_proto::ABORT, proxy_proto::CLEAR}) {
      control_request.set_operation(operation);
      proxy_proto::PprControlReply cleanup_reply;
      grpc::ClientContext cleanup_context;
      require(control_stub
                      ->pprControl(&cleanup_context, control_request,
                                   &cleanup_reply)
                      .ok() &&
                  cleanup_reply.success(),
              "real gRPC cleanup dispatch failed");
    }
    auto proxy = [&](int node) -> ProxyImpl & {
      return *proxies.at(node - 10);
    };
    auto key = [&](uint64_t partial) {
      return PprPartialKey{session, task.task_id,
                           static_cast<uint32_t>(partial)};
    };

    std::vector<uint8_t> expected(kBlockSize, 0);
    for (size_t i = 0; i < plan.leaves.size(); ++i) {
      const auto &leaf = plan.leaves[i];
      require(proxy(leaf.source_node_id)
                  .PreparePprLeaf({key(leaf.partial_id),
                                   static_cast<uint64_t>(task.stripe_id),
                                   kBlockSize, leaf.source_node_id,
                                   leaf.source_block_id, keys[i],
                                   leaf.coefficient}),
              "leaf preparation failed");
      require(!proxy(leaf.source_node_id)
                   .PreparePprLeaf({key(leaf.partial_id),
                                    static_cast<uint64_t>(task.stripe_id),
                                    kBlockSize, leaf.source_node_id,
                                    leaf.source_block_id, keys[i],
                                    leaf.coefficient}),
              "duplicate leaf output accepted");
      for (size_t byte = 0; byte < kBlockSize; ++byte)
        expected[byte] ^= gf_mul(leaf.coefficient, sources[i][byte]);
    }

    const PprPartialKey retry_key{session, 72, 1};
    require(proxy(10).PreparePprLeaf(
                {retry_key, 20, kBlockSize, 10, 40, keys[0], 2}),
            "retry leaf failed");
    require(!proxy(10).ForwardPprPartial(
                {retry_key, 20, 0, kBlockSize, 10, 11, "127.0.0.1", 1}),
            "forward to invalid endpoint succeeded");
    require(proxy(10).HasPprWorkingPartialForTest(retry_key),
            "failed forward consumed working partial");

    PprReduceRequest timeout{{session, 73, 1},
                             std::nullopt,
                             {session, 73, 2},
                             21,
                             0,
                             kBlockSize,
                             10,
                             14,
                             std::chrono::milliseconds(20)};
    require(proxy(14).ReducePprPartial(timeout) == PprWaitResult::Timeout,
            "reduce timeout not reported");
    auto abort_wait = std::async(std::launch::async, [&] {
      PprReduceRequest request{{session, 74, 1},
                               std::nullopt,
                               {session, 74, 2},
                               22,
                               0,
                               kBlockSize,
                               10,
                               14,
                               std::chrono::seconds(2)};
      return proxy(14).ReducePprPartial(request);
    });
    proxy(14).AbortPprTask(session, 74);
    require(abort_wait.get() == PprWaitResult::Aborted,
            "abort did not wake reduce");
    proxy(14).ClearPprTask(session, 74);

    for (size_t round = 0; round < plan.rounds.size(); ++round) {
      for (const auto &transfer : plan.rounds[round].transfers) {
        require(proxy(transfer.sender_node_id)
                    .ForwardPprPartial(
                        {key(transfer.sender_partial_id),
                         static_cast<uint64_t>(task.stripe_id),
                         static_cast<uint32_t>(round), kBlockSize,
                         transfer.sender_node_id, transfer.receiver_node_id,
                         "127.0.0.1",
                         ports.proxy + transfer.receiver_node_id - 10}),
                "forward failed");
        PprReduceRequest reduce{key(transfer.sender_partial_id),
                                std::nullopt,
                                key(transfer.output_partial_id),
                                static_cast<uint64_t>(task.stripe_id),
                                static_cast<uint32_t>(round),
                                kBlockSize,
                                transfer.sender_node_id,
                                transfer.receiver_node_id,
                                std::chrono::seconds(2)};
        if (transfer.receiver_partial_id)
          reduce.local_input = key(*transfer.receiver_partial_id);
        require(proxy(transfer.receiver_node_id).ReducePprPartial(reduce) ==
                    PprWaitResult::Received,
                "reduce failed");
        require(proxy(transfer.receiver_node_id).ReducePprPartial(reduce) ==
                    PprWaitResult::Aborted,
                "duplicate output accepted");
      }
    }

    const auto final_key = key(plan.final_partial_id);
    PprFinalizeRequest bad_final{
        final_key,           kBlockSize,  14, task.failed_block_id,
        "ppr_recovered_bad", "127.0.0.1", 1};
    require(!proxy(14).FinalizePprPartial(bad_final),
            "finalize to invalid endpoint succeeded");
    require(proxy(14).HasPprWorkingPartialForTest(final_key),
            "failed finalize consumed final partial");
    const std::string failed_key =
        "ppr_recovered_" + std::to_string(::getpid());
    require(proxy(14).FinalizePprPartial({final_key, kBlockSize, 14,
                                          task.failed_block_id, failed_key,
                                          "127.0.0.1", ports.proxy + 4}),
            "finalize failed");
    const auto result_path = std::filesystem::path("storage") /
                             std::to_string(ports.datanode + 4) / failed_key;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while ((!std::filesystem::exists(result_path) ||
            std::filesystem::file_size(result_path) != kBlockSize) &&
           std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(std::filesystem::exists(result_path), "recovered file missing");
    require(read_file(result_path) == expected, "PPR result mismatch");
    require(!proxy(14).HasPprWorkingPartialForTest(final_key),
            "successful finalize retained final partial");

    const PprPartialKey validation_key{session, 75, 1};
    require(proxy(10).PreparePprLeaf(
                {validation_key, 23, kBlockSize, 10, 40, keys[0], 2}),
            "validation leaf failed");
    require(proxy(10).ForwardPprPartial({validation_key, 23, 4, kBlockSize, 10,
                                         14, "127.0.0.1", ports.proxy + 4}),
            "validation send failed");
    require(proxy(14).ReducePprPartial({validation_key,
                                        std::nullopt,
                                        {session, 75, 2},
                                        24,
                                        4,
                                        kBlockSize,
                                        10,
                                        14,
                                        std::chrono::seconds(1)}) ==
                PprWaitResult::Aborted,
            "wrong stripe accepted");

    auto reject_metadata = [&](uint64_t task_id, uint32_t sent_round,
                               int sent_sender, size_t sent_size,
                               uint32_t expected_round, int expected_sender,
                               size_t expected_size, const char *message) {
      const PprPartialKey incoming{session, task_id, 1};
      std::vector<uint8_t> payload(sent_size, 0x5a);
      require(proxy(10).SendPprPartial(
                  "127.0.0.1", ports.proxy + 4,
                  {session, task_id, 25, sent_round, 1, sent_sender}, payload),
              "invalid-metadata fixture send failed");
      require(proxy(14).ReducePprPartial({incoming,
                                          std::nullopt,
                                          {session, task_id, 2},
                                          25,
                                          expected_round,
                                          expected_size,
                                          expected_sender,
                                          14,
                                          std::chrono::seconds(1)}) ==
                  PprWaitResult::Aborted,
              message);
    };
    reject_metadata(76, 2, 10, kBlockSize, 2, 11, kBlockSize,
                    "wrong sender accepted");
    reject_metadata(77, 2, 10, kBlockSize, 3, 10, kBlockSize,
                    "wrong round accepted");
    reject_metadata(78, 2, 10, kBlockSize - 1, 2, 10, kBlockSize,
                    "wrong payload size accepted");

    for (int i = 0; i < 4; ++i)
      require(!std::filesystem::exists(std::filesystem::path("storage") /
                                       std::to_string(ports.datanode + 4) /
                                       keys[i]),
              "destination remotely retained a source block");

    for (int i = 0; i < 5; ++i)
      std::filesystem::remove_all(std::filesystem::path("storage") /
                                  std::to_string(ports.datanode + i));
    std::filesystem::remove_all(temp);
    std::cout << "ppr_executor_integration passed\n";
    std::_Exit(0);
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    std::_Exit(1);
  }
}
