#include "datanode.h"
#include "proxy.h"

#include <asio.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace {
using namespace ECProject;
constexpr size_t kBlockSize = 31;
void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
struct Ports { int proxy; int datanode; int coordinator; };
bool ports_free(const std::vector<int> &ports) {
  asio::io_context io;
  std::vector<std::unique_ptr<asio::ip::tcp::acceptor>> held;
  try {
    for (int port : ports) {
      auto a = std::make_unique<asio::ip::tcp::acceptor>(io);
      a->open(asio::ip::tcp::v4());
      a->bind({asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(port)});
      held.push_back(std::move(a));
    }
    return true;
  } catch (...) { return false; }
}
Ports select_ports() {
  for (int attempt = 0; attempt < 500; ++attempt) {
    int seed = (::getpid() + attempt) % 400;
    Ports p{27000 + seed * 10, 38000 + seed * 10, 55000 + seed};
    std::vector<int> candidates{p.coordinator};
    for (int i = 0; i < 7; ++i) {
      candidates.push_back(p.proxy + i);
      candidates.push_back(p.proxy + i + PROXY_PEER_PORT_SHIFT);
      candidates.push_back(p.datanode + i);
      candidates.push_back(p.datanode + i + DATANODE_PORT_SHIFT);
    }
    if (ports_free(candidates)) return p;
  }
  throw std::runtime_error("no free ports");
}
std::vector<uint8_t> source(size_t index) {
  std::vector<uint8_t> data(kBlockSize);
  for (size_t i = 0; i < data.size(); ++i) data[i] = index * 41 + i * 11 + 3;
  return data;
}
void write_file(const std::filesystem::path &path, const std::vector<uint8_t> &data) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char *>(data.data()), data.size());
}
std::vector<uint8_t> read_file(const std::filesystem::path &path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}
proxy_proto::PprControlReply call(proxy_proto::proxyService::Stub &stub,
                                  const proxy_proto::PprControlRequest &request,
                                  bool expect_ok = true) {
  grpc::ClientContext context;
  proxy_proto::PprControlReply reply;
  const auto status = stub.pprControl(&context, request, &reply);
  require((status.ok() && reply.success()) == expect_ok, "unexpected control RPC result");
  return reply;
}
}  // namespace

int main() {
  try {
    const Ports ports = select_ports();
    const auto temp = std::filesystem::temp_directory_path() /
                      ("hlrc-ppr-double-" + std::to_string(::getpid()));
    std::filesystem::create_directories(temp);
    const auto nodes = temp / "nodes.xml";
    const auto parameters = temp / "parameters.xml";
    {
      std::ofstream out(nodes);
      out << "<nodes>\n";
      for (int i = 0; i < 7; ++i)
        out << "<node id=\"" << 10 + i << "\" proxy=\"127.0.0.1:" << ports.proxy + i
            << "\" datanode=\"127.0.0.1:" << ports.datanode + i << "\"/>\n";
      out << "</nodes>\n";
    }
    {
      std::ofstream out(parameters);
      out << "<Configuration><AlignedSize>4096</AlignedSize><UnitSize>8</UnitSize>"
          << "<BlockSize>" << kBlockSize << "</BlockSize><CoordinatorIP>127.0.0.1</CoordinatorIP>"
          << "<CoordinatorPort>" << ports.coordinator << "</CoordinatorPort>"
          << "<AppendMode>UNILRC_MODE</AppendMode><CodeType>AzureLRC</CodeType>"
          << "<k>1</k><r>1</r><z>1</z><NodeNum>7</NodeNum></Configuration>\n";
    }
    std::vector<std::string> keys;
    std::vector<std::vector<uint8_t>> sources;
    for (int i = 0; i < 7; ++i) {
      const auto storage = std::filesystem::path("storage") / std::to_string(ports.datanode + i);
      std::filesystem::remove_all(storage);
      std::filesystem::create_directories(storage);
      if (i < 4) {
        keys.push_back("double_source_" + std::to_string(::getpid()) + "_" + std::to_string(i));
        sources.push_back(source(i));
        write_file(storage / keys.back(), sources.back());
      }
      const std::string endpoint = "127.0.0.1:" + std::to_string(ports.datanode + i);
      std::thread([endpoint, parameters] { DataNode(endpoint, parameters.string()).Run(); }).detach();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    auto *config = Config::getInstance(parameters.string());
    std::vector<std::unique_ptr<ProxyImpl>> proxies;
    std::vector<std::unique_ptr<grpc::Server>> servers;
    std::vector<std::unique_ptr<proxy_proto::proxyService::Stub>> stubs;
    for (int i = 0; i < 7; ++i) {
      proxies.push_back(std::make_unique<ProxyImpl>(
          "127.0.0.1:" + std::to_string(ports.proxy + i), nodes.string(),
          "127.0.0.1:" + std::to_string(ports.coordinator)));
      proxies.back()->m_sys_config = config;
      proxies.back()->m_toolbox = ToolBox::getInstance();
      grpc::ServerBuilder builder;
      builder.AddListeningPort("127.0.0.1:" + std::to_string(ports.proxy + i),
                               grpc::InsecureServerCredentials());
      builder.RegisterService(proxies.back().get());
      servers.push_back(builder.BuildAndStart());
      require(servers.back() != nullptr, "control server failed");
      stubs.push_back(proxy_proto::proxyService::NewStub(grpc::CreateChannel(
          "127.0.0.1:" + std::to_string(ports.proxy + i),
          grpc::InsecureChannelCredentials())));
    }
    const uint64_t session = 88001, task = 73, stripe = 19;
    const std::array<std::array<uint8_t, 2>, 4> coefficients{{{1, 2}, {3, 0}, {5, 7}, {0, 11}}};
    std::vector<uint8_t> expected(kBlockSize * 2, 0);
    for (int i = 0; i < 4; ++i) {
      proxy_proto::PprControlRequest q;
      q.set_operation(proxy_proto::PREPARE_DOUBLE_LEAF);
      q.set_session_id(session); q.set_task_id(task); q.set_output_partial_id(i + 1);
      q.set_stripe_id(stripe); q.set_logical_block_size(kBlockSize);
      q.set_source_node_id(10 + i); q.set_source_block_id(40 + i); q.set_source_key(keys[i]);
      q.add_coefficients(coefficients[i][0]); q.add_coefficients(coefficients[i][1]);
      call(*stubs[i], q);
      std::vector<uint8_t> contribution;
      require(PprGfMultiplyTwoOutputs(sources[i], coefficients[i], contribution), "expected multiply failed");
      for (size_t j = 0; j < expected.size(); ++j) expected[j] ^= contribution[j];
    }
    uint32_t local_partial = 0;
    for (int i = 0; i < 4; ++i) {
      const uint32_t output = 10 + i;
      proxy_proto::PprControlRequest reduce;
      reduce.set_operation(proxy_proto::REDUCE_DOUBLE); reduce.set_session_id(session);
      reduce.set_task_id(task); reduce.set_input_partial_id(i + 1);
      reduce.set_output_partial_id(output); reduce.set_stripe_id(stripe);
      reduce.set_round(i + 1); reduce.set_logical_block_size(kBlockSize);
      reduce.set_sender_node_id(10 + i); reduce.set_receiver_node_id(14);
      reduce.set_timeout_ms(2000);
      if (local_partial) { reduce.set_has_local_partial(true); reduce.set_local_partial_id(local_partial); }
      auto future = std::async(std::launch::async, [&] { return call(*stubs[4], reduce); });
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      proxy_proto::PprControlRequest forward;
      forward.set_operation(proxy_proto::FORWARD_DOUBLE); forward.set_session_id(session);
      forward.set_task_id(task); forward.set_input_partial_id(i + 1); forward.set_stripe_id(stripe);
      forward.set_round(i + 1); forward.set_logical_block_size(kBlockSize);
      forward.set_sender_node_id(10 + i); forward.set_receiver_node_id(14);
      forward.set_receiver_ip("127.0.0.1"); forward.set_receiver_port(ports.proxy + 4);
      call(*stubs[i], forward);
      future.get();
      local_partial = output;
    }
    const std::string first_key = "double_failed_first_" + std::to_string(::getpid());
    const std::string second_key = "double_failed_second_" + std::to_string(::getpid());
    proxy_proto::PprControlRequest finalize;
    finalize.set_operation(proxy_proto::FINALIZE_DOUBLE); finalize.set_session_id(session);
    finalize.set_task_id(task); finalize.set_input_partial_id(local_partial);
    finalize.set_logical_block_size(kBlockSize); finalize.set_destination_node_id(14);
    for (int i = 0; i < 2; ++i) {
      auto *target = finalize.add_targets();
      target->set_failed_block_id(50 + i); target->set_failed_block_key(i ? second_key : first_key);
      target->set_owner_node_id(15 + i); target->set_owner_ip("127.0.0.1");
      target->set_owner_port(ports.datanode + 5 + i);
    }
    finalize.mutable_targets(1)->set_owner_port(ports.datanode + 70);
    call(*stubs[4], finalize, false);
    const auto first_path = std::filesystem::path("storage") /
                            std::to_string(ports.datanode + 5) / first_key;
    require(proxies[4]->HasPprWorkingPartialForTest({session, task, local_partial}),
            "partial finalize consumed working state");
    require(read_file(first_path) ==
                std::vector<uint8_t>(expected.begin(), expected.begin() + kBlockSize),
            "first output was not committed before second failed");
    const auto first_time = std::filesystem::last_write_time(first_path);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    finalize.mutable_targets(1)->set_owner_port(ports.datanode + 6);
    call(*stubs[4], finalize);
    require(std::filesystem::last_write_time(first_path) == first_time,
            "successful first target was written again");
    require(read_file(first_path) ==
                std::vector<uint8_t>(expected.begin(), expected.begin() + kBlockSize),
            "first recovered output mismatch");
    require(read_file(std::filesystem::path("storage") / std::to_string(ports.datanode + 6) / second_key) ==
                std::vector<uint8_t>(expected.begin() + kBlockSize, expected.end()),
            "second recovered output mismatch");
    require(!proxies[4]->HasPprWorkingPartialForTest({session, task, local_partial}),
            "final partial was not consumed");
    for (auto &server : servers) server->Shutdown();
    std::filesystem::remove_all(temp);
    std::cout << "ppr_double_block_executor_integration passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
