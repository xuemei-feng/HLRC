#include "proxy.h"

#include <asio.hpp>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#include <unistd.h>

namespace {
using namespace ECProject;

void require(bool value, const char *message) {
  if (!value) throw std::runtime_error(message);
}

int select_base_port() {
  asio::io_context context;
  for (int n = 0; n < 1000; ++n) {
    int base = 24000 + ((::getpid() + n) % 5000);
    std::vector<std::unique_ptr<asio::ip::tcp::acceptor>> held;
    try {
      for (int port : {base, base + 1, base + PROXY_PEER_PORT_SHIFT,
                       base + 1 + PROXY_PEER_PORT_SHIFT}) {
        auto a = std::make_unique<asio::ip::tcp::acceptor>(context);
        a->open(asio::ip::tcp::v4());
        a->bind({asio::ip::make_address("127.0.0.1"),
                 static_cast<unsigned short>(port)});
        held.push_back(std::move(a));
      }
      return base;
    } catch (const std::exception &) {
    }
  }
  throw std::runtime_error("no free test ports");
}

void write_nodes(const std::filesystem::path &path, int base) {
  std::ofstream out(path);
  out << "<nodes>\n"
      << "<node id=\"10\" proxy=\"127.0.0.1:" << base
      << "\" datanode=\"127.0.0.1:" << base + 5000 << "\"/>\n"
      << "<node id=\"11\" proxy=\"127.0.0.1:" << base + 1
      << "\" datanode=\"127.0.0.1:" << base + 5001 << "\"/>\n"
      << "</nodes>\n";
}

struct RawDispatch {
  uint32_t magic;
  uint16_t version;
  uint16_t operation;
  uint32_t key_size;
  uint64_t payload_size;
  int32_t block_id;
  int32_t append_offset;
  uint32_t flags;
};

bool raw_send(int base, std::array<uint8_t, kPprFrameHeaderSize> header,
              const std::vector<uint8_t> &payload) {
  asio::io_context context;
  asio::ip::tcp::socket socket(context);
  socket.connect({asio::ip::make_address("127.0.0.1"),
                  static_cast<unsigned short>(base + PROXY_PEER_PORT_SHIFT)});
  const std::string key = "ppr-partial";
  RawDispatch dispatch{0x484c5243, 1, 6, static_cast<uint32_t>(key.size()),
                       0, -1, 0, 0};
  asio::write(socket, asio::buffer(&dispatch, sizeof(dispatch)));
  asio::write(socket, asio::buffer(key));
  asio::write(socket, asio::buffer(header));
  if (!payload.empty()) asio::write(socket, asio::buffer(payload));
  uint8_t ack = 0;
  asio::error_code ec;
  asio::read(socket, asio::buffer(&ack, 1), ec);
  return !ec && ack == 1;
}

}  // namespace

int main() {
  try {
    const int base = select_base_port();
    const auto directory = std::filesystem::temp_directory_path() /
                           ("hlrc-ppr-" + std::to_string(::getpid()));
    std::filesystem::create_directories(directory);
    const auto xml = directory / "nodes.xml";
    write_nodes(xml, base);
    ECProject::ProxyImpl receiver("127.0.0.1:" + std::to_string(base),
                                  xml.string(), "127.0.0.1:1");
    ECProject::ProxyImpl sender("127.0.0.1:" + std::to_string(base + 1),
                                xml.string(), "127.0.0.1:1");

    PprPartialMetadata metadata{7, 9, 101, 2, 3, 11};
    std::vector<uint8_t> payload{'p', 'p', 'r'};
    require(sender.SendPprPartial("127.0.0.1", base, metadata, payload),
            "normal send failed");
    PprPartial received;
    require(receiver.WaitPprPartial({7, 9, 3}, std::chrono::seconds(1), received) ==
                PprWaitResult::Received,
            "normal wait failed");
    require(received.payload == payload && received.metadata.stripe_id == 101 &&
                received.metadata.round == 2 &&
                received.metadata.sender_node_id == 11,
            "metadata or payload changed");

    PprPartialMetadata a{8, 20, 200, 1, 1, 10};
    PprPartialMetadata b{8, 21, 201, 2, 2, 11};
    auto fa = std::async(std::launch::async, [&] {
      return sender.SendPprPartial("127.0.0.1", base, a, {1, 2});
    });
    auto fb = std::async(std::launch::async, [&] {
      return sender.SendPprPartial("127.0.0.1", base, b, {3, 4});
    });
    require(fa.get() && fb.get(), "concurrent sends failed");
    require(receiver.WaitPprPartial({8, 21, 2}, std::chrono::seconds(1), received) ==
                PprWaitResult::Received && received.payload == std::vector<uint8_t>({3, 4}),
            "out-of-order task B failed");
    require(receiver.WaitPprPartial({8, 20, 1}, std::chrono::seconds(1), received) ==
                PprWaitResult::Received && received.payload == std::vector<uint8_t>({1, 2}),
            "out-of-order task A failed");

    PprPartialMetadata duplicate{9, 30, 300, 0, 4, 10};
    require(sender.SendPprPartial("127.0.0.1", base, duplicate, {5}),
            "first duplicate-key send failed");
    require(!sender.SendPprPartial("127.0.0.1", base, duplicate, {6}),
            "duplicate key was accepted");
    require(receiver.TakePprPartial({9, 30, 4}, received) &&
                received.payload == std::vector<uint8_t>({5}),
            "duplicate overwrote original payload");

    require(receiver.WaitPprPartial({10, 40, 1}, std::chrono::milliseconds(30),
                                    received) == PprWaitResult::Timeout,
            "timeout was not distinguished");
    auto waiter = std::async(std::launch::async, [&] {
      PprPartial ignored;
      return receiver.WaitPprPartial({11, 50, 1}, std::chrono::seconds(3), ignored);
    });
    receiver.AbortPprTask(11, 50);
    require(waiter.get() == PprWaitResult::Aborted, "abort did not wake waiter");
    require(!sender.SendPprPartial("127.0.0.1", base,
                                   {11, 50, 1, 0, 1, 10}, {7}),
            "aborted task accepted data");
    receiver.ClearPprTask(11, 50);
    require(sender.SendPprPartial("127.0.0.1", base,
                                  {11, 50, 1, 0, 1, 10}, {8}),
            "cleared task could not be reused");
    require(receiver.TakePprPartial({11, 50, 1}, received),
            "clear/reuse payload missing");

    PprPartialMetadata invalid{12, 60, 1, 0, 1, 10};
    invalid.logical_block_size = 1;
    auto good = EncodePprPartialHeader(invalid, 1, PprPayloadChecksum(payload.data(), 1));
    auto bad_magic = good; bad_magic[0] ^= 1;
    require(!raw_send(base, bad_magic, {'p'}), "bad magic accepted");
    auto bad_version = good; bad_version[5] = 3;
    require(!raw_send(base, bad_version, {'p'}), "bad version accepted");
    auto bad_type = good; bad_type[7] = 2;
    require(!raw_send(base, bad_type, {'p'}), "bad type accepted");
    auto bad_length = good;
    bad_length[56] = 0x04; bad_length[57] = 0; bad_length[58] = 0; bad_length[59] = 1;
    require(!raw_send(base, bad_length, {}), "oversized length accepted");
    auto bad_checksum = good; bad_checksum[63] ^= 1;
    require(!raw_send(base, bad_checksum, {'p'}), "bad checksum accepted");
    auto checksum_disabled = invalid;
    checksum_disabled.flags = 0;
    auto no_checksum = EncodePprPartialHeader(checksum_disabled, 1, 0);
    require(raw_send(base, no_checksum, {'q'}),
            "checksum-disabled frame rejected");
    require(receiver.TakePprPartial({12, 60, 1}, received) &&
                received.payload == std::vector<uint8_t>({'q'}),
            "checksum-disabled payload missing");
    auto unknown_flags = no_checksum;
    unknown_flags[47] = 2;
    require(!raw_send(base, unknown_flags, {'r'}),
            "unknown checksum flags accepted");

    std::filesystem::remove_all(directory);
    std::cout << "ppr_transport_integration passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "FAIL: " << error.what() << '\n';
    return 1;
  }
}
