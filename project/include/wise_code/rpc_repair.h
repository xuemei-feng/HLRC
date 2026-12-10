#pragma once
#include "wise_code_repair.grpc.pb.h"
#include <grpcpp/grpcpp.h>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ECProject::WiseCode::RpcRepair {
namespace fs = std::filesystem;
namespace Proto = wise_code_repair_proto;
enum class PlacementState { Healthy, Failed };
constexpr std::uint64_t kDefaultBandwidthKbitPerSecond = 2097152;
std::uint64_t bandwidth_bytes_per_second(std::uint64_t kbit_per_second);
class AggregateBandwidthLimiter {
public:
    explicit AggregateBandwidthLimiter(std::uint64_t kbit_per_second = kDefaultBandwidthKbitPerSecond);
    void set_rate(std::uint64_t kbit_per_second);
    void reset();
    void pace(std::uint64_t payload_bytes);
    std::chrono::system_clock::time_point reserve_system_deadline(std::uint64_t payload_bytes);
    std::uint64_t configured_kbit_per_second() const;
    std::uint64_t configured_bytes_per_second() const;
    std::uint64_t scheduled_payload_bytes() const;
    double theoretical_seconds() const;
private:
    using Clock = std::chrono::steady_clock;
    mutable std::mutex mutex_;
    std::uint64_t kbit_per_second_{};
    std::uint64_t bytes_per_second_{};
    std::uint64_t scheduled_bytes_{};
    Clock::time_point epoch_{Clock::now()};
};
struct PlacementRecord {
    std::uint64_t stripe_id{};
    std::uint32_t chunk_index{};
    std::uint32_t node_id{};
    std::string relative_path;
    std::uint64_t version{1};
    PlacementState state{PlacementState::Healthy};
};
class PlacementCatalog {
public:
    explicit PlacementCatalog(fs::path root);
    void add(PlacementRecord record);
    PlacementRecord get(std::uint64_t stripe, std::uint32_t chunk) const;
    std::vector<PlacementRecord> query_node(std::uint32_t node) const;
    std::vector<PlacementRecord> snapshot() const;
    fs::path resolve(const PlacementRecord& record) const;
    void validate() const;
    void commit(std::uint64_t stripe, std::uint32_t chunk, std::uint32_t old_node,
                std::uint64_t old_version, std::uint32_t new_node, std::string new_path);
    void export_csv(const fs::path& path) const;
    const fs::path& root() const noexcept { return root_; }
private:
    fs::path root_;
    mutable std::mutex mutex_;
    std::map<std::pair<std::uint64_t, std::uint32_t>, PlacementRecord> records_;
};
struct ServiceConfig {
    std::size_t chunk_bytes{};
    std::set<std::uint32_t> failed_nodes;
    std::set<std::uint32_t> replacement_nodes;
    std::set<std::pair<std::uint64_t, std::uint32_t>> fail_reads;
    std::map<std::pair<std::uint64_t, std::uint32_t>, std::chrono::milliseconds> delay_reads;
    std::uint64_t read_bandwidth_kbit = kDefaultBandwidthKbitPerSecond;
    std::uint64_t write_bandwidth_kbit = kDefaultBandwidthKbitPerSecond;
};
class RepairService final : public Proto::WiseCodeRepairService::Service {
public:
    RepairService(std::shared_ptr<PlacementCatalog>, ServiceConfig);
    grpc::Status ReadRanges(grpc::ServerContext*, const Proto::ReadRangesRequest*, Proto::ReadRangesReply*) override;
    grpc::Status WriteReplacement(grpc::ServerContext*, const Proto::WriteReplacementRequest*, Proto::WriteReplacementReply*) override;
    void set_failed_nodes(std::set<std::uint32_t> nodes);
    void set_fail_reads(std::set<std::pair<std::uint64_t, std::uint32_t>> reads);
    void set_delay_reads(std::map<std::pair<std::uint64_t, std::uint32_t>, std::chrono::milliseconds> reads);
    void begin_round();
    void begin_attempt(std::uint64_t stripe, std::uint32_t chunk, std::uint32_t node, const std::string& attempt);
    fs::path replacement_path(std::uint64_t stripe, std::uint32_t chunk, std::uint32_t node) const;
    std::size_t write_rpc_count() const { return writes_.load(); }
    std::size_t successful_read_count() const { return reads_.load(); }
    std::size_t failed_node_read_requests() const { return failed_reads_.load(); }
    std::size_t peak_reads() const { return peak_.load(); }
    std::uint64_t read_paced_bytes() const { return read_limiter_.scheduled_payload_bytes(); }
    std::uint64_t write_paced_bytes() const { return write_limiter_.scheduled_payload_bytes(); }
    double read_pacing_theoretical_seconds() const { return read_limiter_.theoretical_seconds(); }
    double write_pacing_theoretical_seconds() const { return write_limiter_.theoretical_seconds(); }
private:
    std::shared_ptr<PlacementCatalog> catalog_;
    ServiceConfig config_;
    mutable std::mutex mutex_;
    std::atomic<std::size_t> writes_{0}, reads_{0}, failed_reads_{0}, active_{0}, peak_{0};
    AggregateBandwidthLimiter read_limiter_, write_limiter_;
};
class EmbeddedServer {
public:
    EmbeddedServer(std::shared_ptr<PlacementCatalog>, ServiceConfig);
    ~EmbeddedServer();
    std::string address() const;
    RepairService& service() { return service_; }
private:
    RepairService service_;
    int port_{};
    std::unique_ptr<grpc::Server> server_;
    std::thread waiter_;
};
std::shared_ptr<grpc::Channel> connect_loopback(const std::string& address);
void set_deadline(grpc::ClientContext&, std::uint64_t milliseconds);
std::string placement_relative_path(std::uint32_t node, std::uint64_t stripe,
                                    std::uint32_t chunk, bool replacement = false);
}  // namespace ECProject::WiseCode::RpcRepair
