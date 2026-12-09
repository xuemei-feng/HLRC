#include "wise_code/rpc_repair.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <future>
#include <stdexcept>
#include <string>
#include <unistd.h>
namespace R = ECProject::WiseCode::RpcRepair;
namespace P = wise_code_repair_proto;
namespace fs = std::filesystem;
namespace {
void require(bool condition, const std::string& message) { if (!condition) throw std::runtime_error(message); }
fs::path make_root() { std::string pattern = "/tmp/wise_code_rpc_failure_XXXXXX"; std::vector<char> data(pattern.begin(), pattern.end()); data.push_back(0); char* result = ::mkdtemp(data.data()); if (!result) throw std::runtime_error("mkdtemp failed"); return result; }
void write_file(const fs::path& path, const std::string& data) { fs::create_directories(path.parent_path()); std::ofstream output(path, std::ios::binary | std::ios::trunc); output.write(data.data(), data.size()); if (!output) throw std::runtime_error("write fixture failed"); }
P::ReadRangesRequest request(std::uint64_t stripe, std::uint32_t node, std::uint32_t chunk) { P::ReadRangesRequest value; value.set_stripe_id(stripe); value.set_logical_node_id(node); value.set_chunk_index(chunk); auto* range = value.add_ranges(); range->set_offset(0); range->set_length(32); return value; }
grpc::Status read(const std::shared_ptr<grpc::Channel>& channel, const P::ReadRangesRequest& request, std::uint64_t deadline, P::ReadRangesReply* reply) { auto stub = P::WiseCodeRepairService::NewStub(channel); grpc::ClientContext context; R::set_deadline(context, deadline); return stub->ReadRanges(&context, request, reply); }
}
int main() {
    {
        R::AggregateBandwidthLimiter limiter(8000);
        limiter.reset();
        const auto begin = std::chrono::steady_clock::now();
        std::vector<std::future<void>> workers;
        for (int i = 0; i < 4; ++i) workers.push_back(std::async(std::launch::async, [&] { limiter.pace(25000); }));
        for (auto& worker : workers) worker.get();
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        require(elapsed >= 0.085 && elapsed < 0.5, "aggregate limiter did not pace concurrent payload");
        require(limiter.scheduled_payload_bytes() == 100000, "aggregate limiter byte count mismatch");
        limiter.reset();
        require(limiter.scheduled_payload_bytes() == 0, "aggregate limiter reset failed");
        const auto reset_begin = std::chrono::steady_clock::now();
        limiter.pace(50000);
        require(std::chrono::duration<double>(std::chrono::steady_clock::now() - reset_begin).count() >= 0.04, "reset allowed an initial burst");
        limiter.set_rate(0);
        const auto unlimited_begin = std::chrono::steady_clock::now();
        limiter.pace(1000000000);
        require(std::chrono::duration<double>(std::chrono::steady_clock::now() - unlimited_begin).count() < 0.05, "unlimited limiter slept");
        require(limiter.scheduled_payload_bytes() == 0, "unlimited limiter consumed quota");
    }
    const auto root = make_root();
    try {
        auto catalog = std::make_shared<R::PlacementCatalog>(root);
        catalog->add({0, 0, 7, R::placement_relative_path(7, 0, 0), 1, R::PlacementState::Healthy});
        catalog->add({0, 1, 1, R::placement_relative_path(1, 0, 1), 1, R::PlacementState::Healthy});
        write_file(catalog->resolve(catalog->get(0, 0)), std::string(512, 'f'));
        write_file(catalog->resolve(catalog->get(0, 1)), std::string(512, 'h'));
        R::ServiceConfig config; config.chunk_bytes = 512; config.failed_nodes.insert(7); config.replacement_nodes.insert(100); config.fail_reads.insert({0, 1});
        R::EmbeddedServer server(catalog, config); const auto channel = R::connect_loopback(server.address()); const auto replacement = server.service().replacement_path(0, 0, 100);
        write_file(replacement, "stale wrong content"); server.service().begin_attempt(0, 0, 100, "failure"); require(!fs::exists(replacement), "begin_attempt retained stale replacement");
        P::ReadRangesReply failed_reply; const auto failed_status = read(channel, request(0, 1, 1), 1000, &failed_reply); require(failed_status.error_code() == grpc::StatusCode::INTERNAL, "immediate injection did not fail"); require(server.service().write_rpc_count() == 0, "helper failure invoked write RPC"); require(!fs::exists(replacement), "helper failure published replacement");
        server.service().set_fail_reads({}); server.service().set_delay_reads({{{0, 1}, std::chrono::milliseconds(300)}}); server.service().begin_attempt(0, 0, 100, "timeout"); P::ReadRangesReply timeout_reply; const auto timeout_status = read(channel, request(0, 1, 1), 100, &timeout_reply); require(timeout_status.error_code() == grpc::StatusCode::DEADLINE_EXCEEDED, "delay did not hit deadline"); require(server.service().write_rpc_count() == 0, "timeout invoked write RPC"); require(!fs::exists(replacement), "timeout published replacement");
        const auto failed_source = catalog->resolve(catalog->get(0, 0)); fs::rename(failed_source, failed_source.string() + ".missing"); const auto successful_before = server.service().successful_read_count(); const auto rejected_before = server.service().failed_node_read_requests(); P::ReadRangesReply malicious_reply; const auto malicious_status = read(channel, request(0, 7, 0), 1000, &malicious_reply); require(malicious_status.error_code() == grpc::StatusCode::FAILED_PRECONDITION, "failed node request was not rejected"); require(server.service().successful_read_count() == successful_before, "failed node incremented successful reads"); require(server.service().failed_node_read_requests() == rejected_before + 1, "failed node rejection counter mismatch"); require(malicious_reply.storage_read_bytes() == 0, "failed node touched storage accounting");
        fs::remove_all(root); std::cout << "WiseCode RPC failure safety integration test passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; fs::remove_all(root); return 1; }
}
