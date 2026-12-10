#include "datanode.h"
#include "proxy.h"
#include "repair_partial_ops.h"
#include "rp_coordinator_executor.h"
#include <asio.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <unistd.h>
using namespace ECProject;
using namespace ECProject::RepairBoost;
namespace {
constexpr size_t kSize = 257;
constexpr uint32_t kSlice = 32;
void need(bool v, const char *m) {
  if (!v)
    throw std::runtime_error(m);
}
bool free_ports(const std::vector<int> &ps) {
  asio::io_context io;
  std::vector<std::unique_ptr<asio::ip::tcp::acceptor>> a;
  try {
    for (int p : ps) {
      auto x = std::make_unique<asio::ip::tcp::acceptor>(io);
      x->open(asio::ip::tcp::v4());
      x->bind({asio::ip::make_address("127.0.0.1"),
               static_cast<unsigned short>(p)});
      a.push_back(std::move(x));
    }
    return true;
  } catch (...) {
    return false;
  }
}
struct Ports {
  int p, d, c;
};
Ports ports() {
  for (int a = 0; a < 500; ++a) {
    int x = (::getpid() + a) % 400;
    Ports q{21000 + x * 10, 32000 + x * 10, 53000 + x};
    std::vector<int> v{q.c};
    for (int i = 0; i < 5; ++i) {
      v.push_back(q.p + i);
      v.push_back(q.p + i + PROXY_PEER_PORT_SHIFT);
      v.push_back(q.d + i);
      v.push_back(q.d + i + DATANODE_PORT_SHIFT);
    }
    if (free_ports(v))
      return q;
  }
  throw std::runtime_error("ports");
}
std::vector<uint8_t> data(int n) {
  std::vector<uint8_t> x(kSize);
  for (size_t i = 0; i < x.size(); ++i)
    x[i] = (n * 41 + i * 17 + 3) & 255;
  return x;
}
void put(const std::filesystem::path &p, const std::vector<uint8_t> &x) {
  std::ofstream f(p, std::ios::binary);
  f.write((const char *)x.data(), x.size());
}
std::vector<uint8_t> get(const std::filesystem::path &p) {
  std::ifstream f(p, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}
} // namespace
int main() {
  try {
    auto q = ports();
    auto tmp = std::filesystem::temp_directory_path() /
               ("hlrc-rp-" + std::to_string(::getpid()));
    std::filesystem::create_directories(tmp);
    auto nodes = tmp / "nodes.xml", cfg = tmp / "config.xml";
    {
      std::ofstream f(nodes);
      f << "<nodes>\n";
      for (int i = 0; i < 5; ++i)
        f << "<node id=\"" << 10 + i << "\" proxy=\"127.0.0.1:" << q.p + i
          << "\" datanode=\"127.0.0.1:" << q.d + i << "\"/>\n";
      f << "</nodes>\n";
    }
    {
      std::ofstream f(cfg);
      f << "<Configuration><AlignedSize>4096</AlignedSize><UnitSize>8</"
           "UnitSize><BlockSize>"
        << kSize
        << "</BlockSize><CoordinatorIP>127.0.0.1</"
           "CoordinatorIP><CoordinatorPort>"
        << q.c
        << "</CoordinatorPort><AppendMode>UNILRC_MODE</"
           "AppendMode><CodeType>AzureLRC</CodeType><k>1</k><r>1</r><z>1</"
           "z><NodeNum>5</NodeNum></Configuration>";
    }
    std::vector<std::vector<uint8_t>> src;
    std::vector<std::string> keys;
    for (int i = 0; i < 5; ++i) {
      auto dir = std::filesystem::path("storage") / std::to_string(q.d + i);
      std::filesystem::remove_all(dir);
      std::filesystem::create_directories(dir);
      if (i < 4) {
        src.push_back(data(i));
        keys.push_back("rp_s" + std::to_string(::getpid()) + "_" +
                       std::to_string(i));
        put(dir / keys.back(), src.back());
      }
      auto ep = "127.0.0.1:" + std::to_string(q.d + i);
      std::thread([ep, cfg] { DataNode(ep, cfg.string()).Run(); }).detach();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto *config = Config::getInstance(cfg.string());
    std::vector<std::unique_ptr<ProxyImpl>> px;
    std::vector<std::unique_ptr<grpc::Server>> servers;
    for (int i = 0; i < 5; ++i) {
      px.push_back(std::make_unique<ProxyImpl>(
          "127.0.0.1:" + std::to_string(q.p + i), nodes.string(),
          "127.0.0.1:" + std::to_string(q.c)));
      px.back()->m_sys_config = config;
      px.back()->m_toolbox = ToolBox::getInstance();
      grpc::ServerBuilder b;
      b.AddListeningPort("127.0.0.1:" + std::to_string(q.p + i),
                         grpc::InsecureServerCredentials());
      b.RegisterService(px.back().get());
      servers.push_back(b.BuildAndStart());
      need(servers.back() != nullptr, "server");
    }
    NodeRepairPlanTask t{0,
                         19,
                         44,
                         14,
                         14,
                         45,
                         {40, 41, 42, 43},
                         {10, 11, 12, 13},
                         {2, 7, 19, 83}};
    std::map<int, PprNodeEndpoint> ns;
    for (int i = 0; i < 5; ++i)
      ns[10 + i] = {"127.0.0.1", q.p + i, "127.0.0.1", q.d + i};
    std::map<int, PprBlockMetadata> bs;
    for (int i = 0; i < 4; ++i)
      bs[40 + i] = {keys[i], kSize};
    std::string failed = "rp_target_" + std::to_string(::getpid());
    bs[44] = {failed, kSize};
    auto invoke = [&](int n, const RpControlCommand &c) {
      auto stub = proxy_proto::proxyService::NewStub(
          grpc::CreateChannel("127.0.0.1:" + std::to_string(q.p + n - 10),
                              grpc::InsecureChannelCredentials()));
      proxy_proto::RpControlRequest r;
      r.set_session_id(c.session_id);
      r.set_task_id(c.task_id);
      r.set_attempt_id(c.attempt_id);
      r.set_stripe_id(c.stripe_id);
      r.set_stage_index(c.stage_index);
      r.set_stage_count(c.stage_count);
      r.set_node_id(c.node_id);
      r.set_source_block_id(c.source_block_id);
      r.set_source_key(c.source_key);
      r.set_coefficient(c.coefficient);
      r.set_logical_block_size(c.logical_block_size);
      r.set_slice_size(c.slice_size);
      r.set_slice_count(c.slice_count);
      r.set_upstream_node_id(c.upstream_node_id);
      r.set_downstream_node_id(c.downstream_node_id);
      r.set_downstream_ip(c.downstream_ip);
      r.set_downstream_port(c.downstream_port);
      r.set_failed_block_id(c.failed_block_id);
      r.set_failed_block_key(c.failed_block_key);
      r.set_target_datanode_ip(c.target_datanode_ip);
      r.set_target_datanode_port(c.target_datanode_port);
      r.set_timeout_ms(c.timeout.count());
      r.set_window(c.window);
      switch (c.operation) {
      case RpControlOperation::PrepareStage:
        r.set_operation(proxy_proto::RP_PREPARE_STAGE);
        break;
      case RpControlOperation::PrepareTarget:
        r.set_operation(proxy_proto::RP_PREPARE_TARGET);
        break;
      case RpControlOperation::Start:
        r.set_operation(proxy_proto::RP_START);
        break;
      case RpControlOperation::Abort:
        r.set_operation(proxy_proto::RP_ABORT);
        break;
      case RpControlOperation::Clear:
        r.set_operation(proxy_proto::RP_CLEAR);
        break;
      }
      grpc::ClientContext x;
      x.set_deadline(std::chrono::system_clock::now() +
                     std::chrono::seconds(10));
      proxy_proto::RpControlReply y;
      auto z = stub->rpControl(&x, r, &y);
      return RpControlResult{z.ok() && y.success(),
                             z.ok() ? y.error() : z.error_message()};
    };
    std::atomic<bool> overlap{false};
    px[4]->SetRpFirstSliceHookForTest([&] {
      overlap.store(px[0]->RpProcessedSlicesForTest(9001, 1, 7) < 9,
                    std::memory_order_release);
    });
    auto future = std::async(std::launch::async, [&] {
      return execute_rp_single_block_task(t, 9001, 7, ns, bs, kSlice, invoke,
                                          std::chrono::seconds(10), 2);
    });
    auto result = future.get();
    need(result.success, result.error.c_str());
    need(overlap.load(std::memory_order_acquire),
         "no cross-slice overlap observed");
    std::vector<uint8_t> expected(kSize);
    for (size_t j = 0; j < kSize; ++j)
      for (int i = 0; i < 4; ++i)
        expected[j] ^= RepairGfMultiplyByte(src[i][j], t.coefficients[i]);
    need(get(std::filesystem::path("storage") / std::to_string(q.d + 4) /
             failed) == expected,
         "oracle mismatch");
    for (auto &p : px)
      need(p->RpTaskCountForTest() == 0, "clear leaked task");
    for (auto &s : servers)
      s->Shutdown();
    std::cout << "passed\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
