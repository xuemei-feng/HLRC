#include "wise_code/reference_codec.h"
#include "wise_code/rpc_repair.h"
#include "wise_code/single_repair.h"
#include "wise_code_repair.grpc.pb.h"

#include <grpcpp/grpcpp.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace S = W::SingleRepair;
namespace R = W::RpcRepair;
namespace P = wise_code_repair_proto;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxChunkBytes = 32U * 1024U * 1024U;
constexpr int kMaxMessageBytes = 64 * 1024 * 1024;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    fs::path work_dir;
    std::size_t chunk_bytes = 16777216U;
    std::vector<std::size_t> lost{0U, 4U};
    std::size_t warmup = 2U;
    std::size_t iterations = 10U;
    std::size_t rpc_workers = 16U;
    S::BulkRecoveryKernel compute_kernel = S::BulkRecoveryKernel::Simd;
    std::size_t compute_workers = 16U;
    std::string output = "-";
    bool keep_files = false;
    bool sync_write = false;
    std::optional<std::size_t> inject_failure_node;
    std::optional<std::size_t> inject_delay_node;
    std::size_t inject_delay_ms = 0U;
    std::size_t rpc_deadline_ms = 60000U;
    std::uint64_t read_bandwidth_kbit = R::kDefaultBandwidthKbitPerSecond;
    std::uint64_t write_bandwidth_kbit = R::kDefaultBandwidthKbitPerSecond;
};

class FileDescriptor {
public:
    FileDescriptor() = default;
    explicit FileDescriptor(int value) : value_(value) {}
    ~FileDescriptor() { if (value_ >= 0) ::close(value_); }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    FileDescriptor(FileDescriptor&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    int get() const noexcept { return value_; }
private:
    int value_ = -1;
};

struct Range { std::size_t first; std::size_t count; };
struct HelperBuffer {
    std::size_t chunk = 0U;
    std::vector<std::size_t> subchunks;
    std::vector<std::uint8_t> bytes;
};
struct Sample {
    double gather = 0.0;
    double server_read_sum = 0.0;
    double server_read_max = 0.0;
    double assemble = 0.0;
    double compute = 0.0;
    double write_rpc = 0.0;
    double server_write = 0.0;
    double server_sync = 0.0;
    double total = 0.0;
    std::size_t client_max_in_flight = 0U;
    std::size_t server_max_concurrent_reads = 0U;
};
struct Stats { double mean, median, p95, p99, minimum, maximum; };
struct LostResult {
    std::size_t lost = 0U;
    S::RepairPlan plan;
    S::BulkWorkEstimate work;
    std::vector<P::ReadRangesRequest> requests;
    std::size_t merged_ranges = 0U;
    std::size_t request_bytes = 0U;
    std::size_t read_reply_bytes = 0U;
    std::size_t read_payload_bytes = 0U;
    std::size_t storage_read_bytes = 0U;
    std::size_t storage_read_operations = 0U;
    std::size_t write_request_bytes = 0U;
    std::size_t write_reply_bytes = 0U;
    std::vector<Sample> samples;
};

void help(std::ostream& out) {
    out << "Usage: wise_code_rpc_repair_benchmark --work-dir PATH [options]\n"
        << "  --artifact PATH          Coefficient artifact\n"
        << "  --work-dir PATH          Existing caller-owned parent directory (required)\n"
        << "  --chunk-bytes N          Positive bytes divisible by 32, at most 32 MiB (default: 16777216)\n"
        << "  --lost all|INDEX|LIST    Lost chunks (default: 0,4)\n"
        << "  --warmup N               Paired warmup rounds (default: 2)\n"
        << "  --iterations N           Measured paired rounds (default: 10)\n"
        << "  --rpc-workers N          Bounded helper RPC concurrency (default: 16)\n"
        << "  --sync-write BOOL        Request fdatasync (default: false)\n"
        << "  --compute-kernel KERNEL   scalar|optimized|simd-shift|simd (default: simd)\n"
        << "  --compute-workers N       Recovery workers (default: 16)\n"
        << "  --output PATH|-          CSV destination (default: stdout)\n"
        << "  --rpc-deadline-ms N      RPC deadline in milliseconds (default: 60000)\n"
        << "  --read-bandwidth-kbit N  Aggregate read payload rate, 0 is unlimited (default: 2097152)\n"
        << "  --write-bandwidth-kbit N Aggregate write payload rate, 0 is unlimited (default: 2097152)\n"
        << "  --inject-read-failure-node N  Test-only immediate helper failure\n"
        << "  --inject-read-delay-node N    Test-only delayed helper\n"
        << "  --inject-read-delay-ms N      Test-only delay duration\n"
        << "  --keep-files             Keep the unique run directory\n"
        << "  --help                   Show this help\n";
}

std::size_t parse_size(const std::string& text, const std::string& option) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option + " requires a non-negative integer");
    std::size_t used = 0U;
    unsigned long long value = 0U;
    try { value = std::stoull(text, &used); }
    catch (...) { throw std::invalid_argument(option + " requires a non-negative integer"); }
    if (used != text.size() || value > std::numeric_limits<std::size_t>::max()) throw std::invalid_argument(option + " requires a valid integer");
    return static_cast<std::size_t>(value);
}

std::vector<std::size_t> parse_lost(const std::string& text) {
    if (text == "all") {
        std::vector<std::size_t> result(W::Structure::kN);
        for (std::size_t i = 0; i < result.size(); ++i) result[i] = i;
        return result;
    }
    if (text.empty()) throw std::invalid_argument("--lost must not be empty");
    std::vector<std::size_t> result;
    std::set<std::size_t> seen;
    std::size_t begin = 0U;
    while (begin <= text.size()) {
        const auto comma = text.find(',', begin);
        const auto token = text.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin);
        if (token.empty()) throw std::invalid_argument("--lost contains an empty token");
        const auto value = parse_size(token, "--lost");
        if (value >= W::Structure::kN) throw std::invalid_argument("--lost indices must be in 0..99");
        if (!seen.insert(value).second) throw std::invalid_argument("--lost contains a duplicate index");
        result.push_back(value);
        if (comma == std::string::npos) break;
        begin = comma + 1U;
    }
    return result;
}

bool parse_bool(const std::string& text, const std::string& option) {
    if (text == "true" || text == "1") return true;
    if (text == "false" || text == "0") return false;
    throw std::invalid_argument(option + " requires true or false");
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") { help(std::cout); std::exit(0); }
        if (argument == "--keep-files") { options.keep_files = true; continue; }
        if (argument.rfind("--", 0U) != 0U) throw std::invalid_argument("unexpected positional argument: " + argument);
        if (++i >= argc) throw std::invalid_argument("missing value for " + argument);
        const std::string value = argv[i];
        if (argument == "--artifact") options.artifact = value;
        else if (argument == "--work-dir") options.work_dir = value;
        else if (argument == "--chunk-bytes") options.chunk_bytes = parse_size(value, argument);
        else if (argument == "--lost") options.lost = parse_lost(value);
        else if (argument == "--warmup") options.warmup = parse_size(value, argument);
        else if (argument == "--iterations") options.iterations = parse_size(value, argument);
        else if (argument == "--rpc-workers") options.rpc_workers = parse_size(value, argument);
        else if (argument == "--sync-write") options.sync_write = parse_bool(value, argument);
        else if (argument == "--compute-kernel") {
            if (value == "scalar") options.compute_kernel = S::BulkRecoveryKernel::Scalar;
            else if (value == "optimized") options.compute_kernel = S::BulkRecoveryKernel::Optimized;
            else if (value == "simd-shift") options.compute_kernel = S::BulkRecoveryKernel::SimdShift;
            else if (value == "simd") options.compute_kernel = S::BulkRecoveryKernel::Simd;
            else throw std::invalid_argument("--compute-kernel must be scalar, optimized, simd-shift, or simd");
        }
        else if (argument == "--compute-workers") options.compute_workers = parse_size(value, argument);
        else if (argument == "--output") options.output = value;
        else if (argument == "--rpc-deadline-ms") options.rpc_deadline_ms = parse_size(value, argument);
        else if (argument == "--read-bandwidth-kbit") options.read_bandwidth_kbit = parse_size(value, argument);
        else if (argument == "--write-bandwidth-kbit") options.write_bandwidth_kbit = parse_size(value, argument);
        else if (argument == "--inject-read-failure-node") options.inject_failure_node = parse_size(value, argument);
        else if (argument == "--inject-read-delay-node") options.inject_delay_node = parse_size(value, argument);
        else if (argument == "--inject-read-delay-ms") options.inject_delay_ms = parse_size(value, argument);
        else throw std::invalid_argument("unknown option: " + argument);
    }
    if (options.work_dir.empty()) throw std::invalid_argument("--work-dir is required");
    if (options.chunk_bytes == 0U || options.chunk_bytes % 32U != 0U || options.chunk_bytes > kMaxChunkBytes) throw std::invalid_argument("--chunk-bytes must be positive, divisible by 32, and at most 33554432");
    if (options.iterations == 0U) throw std::invalid_argument("--iterations must be greater than zero");
    if (options.rpc_workers == 0U) throw std::invalid_argument("--rpc-workers must be greater than zero");
    if (options.compute_workers == 0U) throw std::invalid_argument("--compute-workers must be greater than zero");
    if (options.output.empty()) throw std::invalid_argument("--output must not be empty");
    if (options.rpc_deadline_ms == 0U) throw std::invalid_argument("--rpc-deadline-ms must be greater than zero");
    if (options.inject_failure_node && *options.inject_failure_node >= W::Structure::kN) throw std::invalid_argument("injected node must be in 0..99");
    if (options.inject_delay_node && *options.inject_delay_node >= W::Structure::kN) throw std::invalid_argument("injected node must be in 0..99");
    return options;
}

FileDescriptor open_file(const fs::path& path, int flags, mode_t mode = 0) {
    const int fd = mode == 0 ? ::open(path.c_str(), flags) : ::open(path.c_str(), flags, mode);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open " + path.string());
    return FileDescriptor(fd);
}

std::size_t write_exact(int fd, const std::uint8_t* data, std::size_t size) {
    std::size_t done = 0U, calls = 0U;
    while (done < size) {
        const ssize_t result = ::write(fd, data + done, size - done);
        ++calls;
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::system_error(result < 0 ? errno : EIO, std::generic_category(), "write");
        done += static_cast<std::size_t>(result);
    }
    return calls;
}

std::size_t pread_exact(int fd, std::uint8_t* data, std::size_t size, std::uint64_t offset) {
    std::size_t done = 0U, calls = 0U;
    while (done < size) {
        const ssize_t result = ::pread(fd, data + done, size - done, static_cast<off_t>(offset + done));
        ++calls;
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::system_error(result < 0 ? errno : EIO, std::generic_category(), "pread");
        done += static_cast<std::size_t>(result);
    }
    return calls;
}

std::string chunk_name(std::size_t chunk) {
    std::ostringstream out;
    out << "stripe_000000_chunk_" << std::setw(3) << std::setfill('0') << chunk << ".bin";
    return out.str();
}
fs::path chunk_path(const fs::path& run, std::size_t chunk) {
    std::ostringstream node;
    node << "node_" << std::setw(3) << std::setfill('0') << chunk;
    return run / node.str() / chunk_name(chunk);
}
fs::path replacement_path(const fs::path& run, std::size_t lost) {
    return chunk_path(run, lost).parent_path() / (chunk_name(lost) + ".rpc_replacement");
}
fs::path create_run_directory(const fs::path& work_dir) {
    if (!fs::exists(work_dir) || !fs::is_directory(work_dir)) throw std::invalid_argument("--work-dir must name an existing directory");
    std::string pattern = (fs::absolute(work_dir) / "wise_code_phase2b_XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    char* result = ::mkdtemp(buffer.data());
    if (!result) throw std::system_error(errno, std::generic_category(), "mkdtemp");
    return result;
}

C::CodewordChunks make_template(const std::string& artifact) {
    C::Encoder encoder(artifact);
    C::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk)
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk)
            data[chunk][subchunk] = static_cast<W::GF16::Element>((chunk * 811U + subchunk * 4051U + 0x2345U) & 0xFFFFU);
    const auto parity = encoder.encode(data);
    C::CodewordChunks result{};
    std::copy(data.begin(), data.end(), result.begin());
    std::copy(parity.begin(), parity.end(), result.begin() + W::Structure::kK);
    return result;
}

void generate_files(const fs::path& run, std::size_t chunk_bytes, const C::CodewordChunks& codeword) {
    const std::size_t subchunk_bytes = chunk_bytes / W::Structure::kAlpha;
    std::vector<std::uint8_t> buffer(subchunk_bytes);
    for (std::size_t chunk = 0; chunk < W::Structure::kN; ++chunk) {
        const auto path = chunk_path(run, chunk);
        fs::create_directories(path.parent_path());
        auto fd = open_file(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
            const auto value = codeword[chunk][subchunk];
            for (std::size_t offset = 0; offset < buffer.size(); offset += 2U) {
                buffer[offset] = static_cast<std::uint8_t>(value >> 8U);
                buffer[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
            }
            write_exact(fd.get(), buffer.data(), buffer.size());
        }
    }
}

void compare_files(const fs::path& lhs, const fs::path& rhs, std::size_t expected_size) {
    auto left = open_file(lhs, O_RDONLY), right = open_file(rhs, O_RDONLY);
    std::vector<std::uint8_t> a(65536U), b(65536U);
    for (std::size_t offset = 0; offset < expected_size;) {
        const auto size = std::min(a.size(), expected_size - offset);
        pread_exact(left.get(), a.data(), size, offset);
        pread_exact(right.get(), b.data(), size, offset);
        if (!std::equal(a.begin(), a.begin() + size, b.begin())) throw std::runtime_error("full recovered-file comparison failed");
        offset += size;
    }
}

std::vector<Range> merge_ranges(const std::vector<std::size_t>& subchunks) {
    std::vector<Range> ranges;
    for (const auto subchunk : subchunks) {
        if (!ranges.empty() && ranges.back().first + ranges.back().count == subchunk) ++ranges.back().count;
        else ranges.push_back({subchunk, 1U});
    }
    return ranges;
}

class RepairService final : public P::WiseCodeRepairService::Service {
public:
    RepairService(fs::path root, std::size_t chunk_bytes, std::optional<std::size_t> failure,
                  std::optional<std::size_t> delay, std::size_t delay_ms,
                  std::uint64_t read_bandwidth_kbit, std::uint64_t write_bandwidth_kbit)
        : root_(std::move(root)), chunk_bytes_(chunk_bytes), inject_failure_node_(failure),
          inject_delay_node_(delay), inject_delay_ms_(delay_ms),
          read_limiter_(read_bandwidth_kbit), write_limiter_(write_bandwidth_kbit) {}

    void begin_round(std::size_t failed_node) {
        failed_node_.store(failed_node);
        if (active_reads_.load() != 0U) throw std::logic_error("cannot reset read concurrency while requests are active");
        peak_reads_.store(0U);
        read_limiter_.reset();
        write_limiter_.reset();
    }

    std::size_t peak_reads() const noexcept { return peak_reads_.load(); }
    std::size_t failed_node_read_requests() const noexcept { return failed_node_read_requests_.load(); }
    std::size_t write_rpc_count() const noexcept { return write_rpc_count_.load(); }

    grpc::Status ReadRanges(grpc::ServerContext*, const P::ReadRangesRequest* request, P::ReadRangesReply* reply) override {
        if (request->logical_node_id() == failed_node_.load()) {
            ++failed_node_read_requests_;
            return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "logical node is failed");
        }
        if (inject_failure_node_ && request->logical_node_id() == *inject_failure_node_)
            return grpc::Status(grpc::StatusCode::INTERNAL, "injected read failure");
        if (inject_delay_node_ && request->logical_node_id() == *inject_delay_node_)
            std::this_thread::sleep_for(std::chrono::milliseconds(inject_delay_ms_));
        if (request->stripe_id() != 0U || request->logical_node_id() >= W::Structure::kN || request->chunk_index() >= W::Structure::kN ||
            request->logical_node_id() != request->chunk_index() || request->ranges().empty()) return invalid("invalid stripe, node, chunk, or empty ranges");
        std::uint64_t previous_end = 0U;
        for (int i = 0; i < request->ranges_size(); ++i) {
            const auto& range = request->ranges(i);
            if (range.length() == 0U || range.offset() > std::numeric_limits<std::uint64_t>::max() - range.length() ||
                range.offset() + range.length() > chunk_bytes_ || (i != 0 && range.offset() < previous_end)) return invalid("ranges must be non-empty, bounded, sorted, and non-overlapping");
            previous_end = range.offset() + range.length();
        }
        struct ActiveReadGuard {
            explicit ActiveReadGuard(RepairService& service) : service_(service) {
                const auto active = service_.active_reads_.fetch_add(1U) + 1U;
                auto peak = service_.peak_reads_.load();
                while (active > peak && !service_.peak_reads_.compare_exchange_weak(peak, active)) {}
            }
            ~ActiveReadGuard() { service_.active_reads_.fetch_sub(1U); }
            RepairService& service_;
        } guard(*this);
        try {
            auto fd = open_file(chunk_path(root_, request->chunk_index()), O_RDONLY);
            const auto begin = Clock::now();
            std::size_t bytes = 0U, operations = 0U;
            for (const auto& range : request->ranges()) {
                std::string* payload = reply->add_payloads();
                payload->resize(static_cast<std::size_t>(range.length()));
                operations += pread_exact(fd.get(), reinterpret_cast<std::uint8_t*>(payload->data()), payload->size(), range.offset());
                bytes += payload->size();
            }
            reply->set_storage_read_bytes(bytes);
            reply->set_read_operations(operations);
            reply->set_storage_read_seconds(std::chrono::duration<double>(Clock::now() - begin).count());
            reply->set_logical_node_id(request->logical_node_id());
            reply->set_chunk_index(request->chunk_index());
            read_limiter_.pace(bytes);
            return grpc::Status::OK;
        } catch (const std::exception& error) { return grpc::Status(grpc::StatusCode::INTERNAL, error.what()); }
    }

    grpc::Status WriteReplacement(grpc::ServerContext*, const P::WriteReplacementRequest* request, P::WriteReplacementReply* reply) override {
        ++write_rpc_count_;
        if (request->stripe_id() != 0U || request->logical_node_id() >= W::Structure::kN || request->chunk_index() >= W::Structure::kN ||
            request->logical_node_id() != request->chunk_index() || request->data().size() != chunk_bytes_) return invalid("invalid write metadata or replacement size");
        try {
            const auto path = replacement_path(root_, request->chunk_index());
            const auto temporary = fs::path(path.string() + ".tmp");
            std::error_code ignored;
            fs::remove(temporary, ignored);
            auto fd = open_file(temporary, O_WRONLY | O_CREAT | O_EXCL, 0644);
            const auto write_begin = Clock::now();
            const auto operations = write_exact(fd.get(), reinterpret_cast<const std::uint8_t*>(request->data().data()), request->data().size());
            const auto write_end = Clock::now();
            double sync_seconds = 0.0;
            if (request->sync_write()) {
                const auto sync_begin = Clock::now();
                if (::fdatasync(fd.get()) != 0) throw std::system_error(errno, std::generic_category(), "fdatasync");
                sync_seconds = std::chrono::duration<double>(Clock::now() - sync_begin).count();
            }
            if (::rename(temporary.c_str(), path.c_str()) != 0) throw std::system_error(errno, std::generic_category(), "rename");
            write_limiter_.pace(request->data().size());
            reply->set_storage_write_bytes(request->data().size());
            reply->set_write_operations(operations);
            reply->set_write_seconds(std::chrono::duration<double>(write_end - write_begin).count());
            reply->set_sync_seconds(sync_seconds);
            reply->set_path(path.string());
            reply->set_ok(true);
            return grpc::Status::OK;
        } catch (const std::exception& error) { return grpc::Status(grpc::StatusCode::INTERNAL, error.what()); }
    }
private:
    static grpc::Status invalid(const std::string& message) { return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, message); }
    fs::path root_;
    std::size_t chunk_bytes_;
    std::atomic<std::size_t> active_reads_{0U};
    std::atomic<std::size_t> peak_reads_{0U};
    std::atomic<std::size_t> failed_node_{W::Structure::kN};
    std::atomic<std::size_t> failed_node_read_requests_{0U};
    std::atomic<std::size_t> write_rpc_count_{0U};
    std::optional<std::size_t> inject_failure_node_, inject_delay_node_;
    std::size_t inject_delay_ms_ = 0U;
    R::AggregateBandwidthLimiter read_limiter_, write_limiter_;
};

class EmbeddedServer {
public:
    EmbeddedServer(const fs::path& root, const Options& options)
        : service_(root, options.chunk_bytes, options.inject_failure_node,
                   options.inject_delay_node, options.inject_delay_ms,
                   options.read_bandwidth_kbit, options.write_bandwidth_kbit) {
        grpc::ServerBuilder builder;
        builder.SetMaxReceiveMessageSize(kMaxMessageBytes);
        builder.SetMaxSendMessageSize(kMaxMessageBytes);
        builder.AddListeningPort("127.0.0.1:0", grpc::InsecureServerCredentials(), &port_);
        builder.RegisterService(&service_);
        server_ = builder.BuildAndStart();
        if (!server_ || port_ == 0) throw std::runtime_error("failed to start embedded loopback gRPC server");
        waiter_ = std::thread([this] { server_->Wait(); });
    }
    ~EmbeddedServer() { if (server_) server_->Shutdown(); if (waiter_.joinable()) waiter_.join(); }
    std::string address() const { return "127.0.0.1:" + std::to_string(port_); }
    void begin_round(std::size_t failed) { service_.begin_round(failed); }
    std::size_t peak_reads() const noexcept { return service_.peak_reads(); }
    std::size_t failed_node_read_requests() const noexcept { return service_.failed_node_read_requests(); }
    std::size_t write_rpc_count() const noexcept { return service_.write_rpc_count(); }
private:
    RepairService service_;
    int port_ = 0;
    std::unique_ptr<grpc::Server> server_;
    std::thread waiter_;
};

void deadline(grpc::ClientContext& context, std::size_t ms) { context.set_deadline(std::chrono::system_clock::now() + std::chrono::milliseconds(ms)); }

LostResult prepare_result(std::size_t lost, const S::Repairer& repairer, std::size_t chunk_bytes) {
    LostResult result;
    result.lost = lost;
    result.plan = repairer.plan(lost);
    result.work = repairer.bulk_work_estimate(lost);
    const auto subchunk_bytes = chunk_bytes / W::Structure::kAlpha;
    for (const auto& helper : result.plan.helpers) {
        if (helper.chunk == lost) throw std::logic_error("repair plan requests lost source");
        P::ReadRangesRequest request;
        request.set_stripe_id(0U);
        request.set_logical_node_id(helper.chunk);
        request.set_chunk_index(helper.chunk);
        for (const auto& range : merge_ranges(helper.subchunks)) {
            auto* output = request.add_ranges();
            output->set_offset(range.first * subchunk_bytes);
            output->set_length(range.count * subchunk_bytes);
            ++result.merged_ranges;
        }
        result.request_bytes += request.ByteSizeLong();
        result.requests.push_back(std::move(request));
    }
    if (result.requests.size() != 99U) throw std::logic_error("repair plan must produce 99 helper RPCs");
    return result;
}

Sample execute_once(const Options& options, const fs::path& run,
                    const std::shared_ptr<grpc::Channel>& channel, EmbeddedServer& server,
                    const S::Repairer& repairer, LostResult& result) {
    const auto subchunk_bytes = options.chunk_bytes / W::Structure::kAlpha;
    std::vector<P::ReadRangesReply> replies(result.requests.size());
    std::atomic<std::size_t> next{0U}, active{0U}, peak{0U};
    std::mutex error_mutex;
    std::exception_ptr error;
    std::atomic<bool> failed{false};
    server.begin_round(result.lost);
    const auto writes_before_attempt = server.write_rpc_count();
    if (options.inject_failure_node || options.inject_delay_node) {
        auto stale = open_file(replacement_path(run, result.lost), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        const std::string marker = "stale replacement from previous attempt";
        write_exact(stale.get(), reinterpret_cast<const std::uint8_t*>(marker.data()), marker.size());
    }
    std::error_code stale_error;
    fs::remove(replacement_path(run, result.lost), stale_error);
    const auto total_begin = Clock::now();
    const auto gather_begin = Clock::now();
    const auto worker_count = std::min(options.rpc_workers, result.requests.size());
    std::vector<std::future<void>> futures;
    for (std::size_t worker = 0; worker < worker_count; ++worker) {
        futures.push_back(std::async(std::launch::async, [&] {
            auto worker_stub = P::WiseCodeRepairService::NewStub(channel);
            while (true) {
                const auto index = next.fetch_add(1U);
                if (index >= result.requests.size()) return;
                const auto now = active.fetch_add(1U) + 1U;
                auto observed = peak.load();
                while (now > observed && !peak.compare_exchange_weak(observed, now)) {}
                try {
                    grpc::ClientContext context;
                    deadline(context, options.rpc_deadline_ms);
                    const auto status = worker_stub->ReadRanges(&context, result.requests[index], &replies[index]);
                    if (!status.ok()) throw std::runtime_error("ReadRanges helper " + std::to_string(index) + ": " + status.error_message());
                } catch (...) {
                    std::lock_guard<std::mutex> lock(error_mutex);
                    if (!error) error = std::current_exception();
                    failed.store(true);
                }
                active.fetch_sub(1U);
                if (failed.load()) return;
            }
        }));
    }
    for (auto& future : futures) future.get();
    if (error) {
        if (server.write_rpc_count() != writes_before_attempt)
            throw std::runtime_error("failed helper attempt invoked WriteReplacement");
        std::rethrow_exception(error);
    }
    const auto server_peak = server.peak_reads();
    const auto gather_end = Clock::now();

    std::vector<HelperBuffer> buffers;
    std::size_t reply_bytes = 0U, payload_bytes = 0U, storage_bytes = 0U, read_ops = 0U;
    double server_sum = 0.0, server_max = 0.0;
    for (std::size_t i = 0; i < replies.size(); ++i) {
        const auto& request = result.requests[i];
        const auto& reply = replies[i];
        if (reply.logical_node_id() != request.logical_node_id() || reply.chunk_index() != request.chunk_index() || reply.payloads_size() != request.ranges_size()) throw std::runtime_error("helper reply identity or range count mismatch");
        HelperBuffer buffer;
        buffer.chunk = request.chunk_index();
        const auto& planned = result.plan.helpers[i];
        if (planned.chunk != buffer.chunk) throw std::runtime_error("helper ordering mismatch");
        buffer.subchunks = planned.subchunks;
        for (int range = 0; range < reply.payloads_size(); ++range) {
            if (reply.payloads(range).size() != request.ranges(range).length()) throw std::runtime_error("helper payload length mismatch");
            buffer.bytes.insert(buffer.bytes.end(), reply.payloads(range).begin(), reply.payloads(range).end());
            payload_bytes += reply.payloads(range).size();
        }
        const std::size_t expected = planned.subchunks.size() * subchunk_bytes;
        if (buffer.bytes.size() != expected || reply.storage_read_bytes() != expected) throw std::runtime_error("helper storage or assembled byte count mismatch");
        reply_bytes += reply.ByteSizeLong();
        storage_bytes += reply.storage_read_bytes();
        read_ops += reply.read_operations();
        server_sum += reply.storage_read_seconds();
        server_max = std::max(server_max, reply.storage_read_seconds());
        buffers.push_back(std::move(buffer));
    }
    const auto assemble_end = Clock::now();
    const auto expected_payload = result.plan.total_elements * subchunk_bytes;
    if (payload_bytes != expected_payload || storage_bytes != expected_payload) throw std::runtime_error("aggregate helper bytes mismatch");

    const auto recovered = repairer.recover_bulk_bytes_with_reader(result.lost, subchunk_bytes / 2U,
        [&](std::size_t chunk, std::size_t subchunk) -> S::BulkByteView {
            if (chunk == result.lost) throw std::logic_error("bulk reader requested lost source");
            const auto helper = std::find_if(buffers.begin(), buffers.end(), [&](const HelperBuffer& value) { return value.chunk == chunk; });
            if (helper == buffers.end()) throw std::logic_error("bulk reader requested unknown helper");
            const auto position = std::lower_bound(helper->subchunks.begin(), helper->subchunks.end(), subchunk);
            if (position == helper->subchunks.end() || *position != subchunk) throw std::logic_error("bulk reader requested unknown subchunk");
            return {helper->bytes.data() + static_cast<std::size_t>(position - helper->subchunks.begin()) * subchunk_bytes, subchunk_bytes};
        }, {options.compute_kernel, options.compute_workers});
    const auto compute_end = Clock::now();

    P::WriteReplacementRequest write_request;
    write_request.set_stripe_id(0U);
    write_request.set_logical_node_id(result.lost);
    write_request.set_chunk_index(result.lost);
    write_request.set_data(recovered.data(), recovered.size());
    write_request.set_sync_write(options.sync_write);
    const auto write_request_bytes = write_request.ByteSizeLong();
    P::WriteReplacementReply write_reply;
    grpc::ClientContext write_context;
    deadline(write_context, options.rpc_deadline_ms);
    const auto write_begin = Clock::now();
    auto write_stub = P::WiseCodeRepairService::NewStub(channel);
    const auto write_status = write_stub->WriteReplacement(&write_context, write_request, &write_reply);
    const auto write_end = Clock::now();
    if (!write_status.ok()) throw std::runtime_error("WriteReplacement: " + write_status.error_message());
    if (!write_reply.ok() || write_reply.storage_write_bytes() != options.chunk_bytes || write_reply.path() != replacement_path(run, result.lost).string()) throw std::runtime_error("write reply invariant mismatch");

    if (result.read_reply_bytes == 0U) {
        result.read_reply_bytes = reply_bytes;
        result.read_payload_bytes = payload_bytes;
        result.storage_read_bytes = storage_bytes;
        result.storage_read_operations = read_ops;
        result.write_request_bytes = write_request_bytes;
        result.write_reply_bytes = write_reply.ByteSizeLong();
    } else if (result.read_reply_bytes != reply_bytes || result.read_payload_bytes != payload_bytes || result.storage_read_bytes != storage_bytes || result.storage_read_operations != read_ops || result.write_request_bytes != write_request_bytes || result.write_reply_bytes != write_reply.ByteSizeLong()) {
        throw std::runtime_error("per-round RPC byte or operation counts changed");
    }
    compare_files(replacement_path(run, result.lost), chunk_path(run, result.lost), options.chunk_bytes);
    const auto seconds = [](Clock::time_point begin, Clock::time_point end) { return std::chrono::duration<double>(end - begin).count(); };
    return {seconds(gather_begin, gather_end), server_sum, server_max, seconds(gather_end, assemble_end),
            seconds(assemble_end, compute_end), seconds(write_begin, write_end), write_reply.write_seconds(),
            write_reply.sync_seconds(), seconds(total_begin, write_end), peak.load(), server_peak};
}

Stats summarize(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const auto rank = [&](double q) { return values[std::max<std::size_t>(1U, static_cast<std::size_t>(std::ceil(q * values.size()))) - 1U]; };
    double sum = 0.0;
    for (double value : values) sum += value;
    return {sum / values.size(), rank(0.5), rank(0.95), rank(0.99), values.front(), values.back()};
}
void append_stats(std::ostream& out, const Stats& stats) { out << ',' << stats.mean << ',' << stats.median << ',' << stats.p95 << ',' << stats.p99 << ',' << stats.minimum << ',' << stats.maximum; }
std::string csv_escape(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string result = "\"";
    for (char c : value) result += c == '\"' ? "\"\"" : std::string(1U, c);
    return result + "\"";
}

int run(const Options& options) {
    const auto run_dir = create_run_directory(options.work_dir);
    try {
        std::cerr << "Generating one valid stripe in " << run_dir << '\n';
        generate_files(run_dir, options.chunk_bytes, make_template(options.artifact));
        S::Repairer repairer(options.artifact);
        std::vector<LostResult> results;
        for (const auto lost : options.lost) results.push_back(prepare_result(lost, repairer, options.chunk_bytes));
        EmbeddedServer server(run_dir, options);
        grpc::ChannelArguments arguments;
        arguments.SetMaxReceiveMessageSize(kMaxMessageBytes);
        arguments.SetMaxSendMessageSize(kMaxMessageBytes);
        auto channel = grpc::CreateCustomChannel(server.address(), grpc::InsecureChannelCredentials(), arguments);
        if (!channel->WaitForConnected(std::chrono::system_clock::now() + std::chrono::seconds(10))) throw std::runtime_error("loopback gRPC channel did not become ready");
        for (const auto lost : options.lost) {
            server.begin_round(lost);
            P::ReadRangesRequest malicious;
            malicious.set_stripe_id(0U);
            malicious.set_logical_node_id(lost);
            malicious.set_chunk_index(lost);
            auto* range = malicious.add_ranges();
            range->set_offset(0U);
            range->set_length(options.chunk_bytes / W::Structure::kAlpha);
            P::ReadRangesReply reply;
            grpc::ClientContext context;
            deadline(context, options.rpc_deadline_ms);
            auto status = P::WiseCodeRepairService::NewStub(channel)->ReadRanges(&context, malicious, &reply);
            if (status.error_code() != grpc::StatusCode::FAILED_PRECONDITION || reply.storage_read_bytes() != 0U)
                throw std::runtime_error("failed-source safety self-test did not reject before storage");
        }
        const auto rounds = options.warmup + options.iterations;
        for (std::size_t round = 0; round < rounds; ++round) {
            for (std::size_t position = 0; position < results.size(); ++position) {
                const auto index = round % 2U == 0U ? position : results.size() - 1U - position;
                auto sample = execute_once(options, run_dir, channel, server, repairer, results[index]);
                if (round >= options.warmup) results[index].samples.push_back(sample);
            }
        }
        std::ofstream file;
        std::ostream* out = &std::cout;
        if (options.output != "-") { file.open(options.output, std::ios::trunc); if (!file) throw std::runtime_error("cannot open output file"); out = &file; }
        *out << "lost_chunk,chunk_bytes,subchunk_bytes,helper_count,helper_read_rpc_count,rpc_count,rpc_workers,compute_kernel,compute_kernel_requested,compute_kernel_effective,compute_workers,client_max_in_flight_observed,server_max_concurrent_reads_observed,planned_subchunks,merged_ranges,logical_payload_bytes,server_storage_read_bytes,storage_read_operations,request_serialized_bytes,read_reply_serialized_bytes,read_reply_payload_bytes,write_request_serialized_bytes,write_payload_bytes,write_reply_serialized_bytes,warmup,iterations,sample_count,order_policy,read_bandwidth_kbit,read_bandwidth_bytes_per_second,write_bandwidth_kbit,write_bandwidth_bytes_per_second,theoretical_read_pacing_seconds,theoretical_write_pacing_seconds";
        for (const std::string stage : {"dispatch_to_gather_wall", "aggregate_server_read", "max_server_read", "coordinator_deserialize_assemble", "compute", "write_rpc_wall", "server_write", "server_sync", "total"})
            *out << ',' << stage << "_seconds_mean," << stage << "_seconds_median," << stage << "_seconds_p95," << stage << "_seconds_p99," << stage << "_seconds_min," << stage << "_seconds_max";
        *out << ",files_kept,run_directory,cache_mode,measured_scope\n" << std::fixed << std::setprecision(9);
        for (const auto& result : results) {
            std::vector<double> gather, sum, maximum, assemble, compute, write, server_write, sync, total;
            std::size_t client_peak = 0U, server_peak = 0U;
            for (const auto& sample : result.samples) {
                gather.push_back(sample.gather); sum.push_back(sample.server_read_sum); maximum.push_back(sample.server_read_max); assemble.push_back(sample.assemble); compute.push_back(sample.compute); write.push_back(sample.write_rpc); server_write.push_back(sample.server_write); sync.push_back(sample.server_sync); total.push_back(sample.total);
                client_peak = std::max(client_peak, sample.client_max_in_flight);
                server_peak = std::max(server_peak, sample.server_max_concurrent_reads);
            }
            *out << result.lost << ',' << options.chunk_bytes << ',' << options.chunk_bytes / W::Structure::kAlpha
                 << ",99,99,100," << options.rpc_workers << ','
                 << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ','
                 << S::bulk_recovery_kernel_name(options.compute_kernel) << ','
                 << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ',' << options.compute_workers << ',' << client_peak << ',' << server_peak << ',' << result.plan.total_elements << ',' << result.merged_ranges
                 << ',' << result.plan.total_elements * (options.chunk_bytes / W::Structure::kAlpha) << ',' << result.storage_read_bytes << ',' << result.storage_read_operations
                 << ',' << result.request_bytes << ',' << result.read_reply_bytes << ',' << result.read_payload_bytes << ',' << result.write_request_bytes << ',' << options.chunk_bytes << ',' << result.write_reply_bytes
                 << ',' << options.warmup << ',' << options.iterations << ',' << result.samples.size() << ",alternating_forward_reverse"
                 << ',' << options.read_bandwidth_kbit << ',' << R::bandwidth_bytes_per_second(options.read_bandwidth_kbit)
                 << ',' << options.write_bandwidth_kbit << ',' << R::bandwidth_bytes_per_second(options.write_bandwidth_kbit)
                 << ',' << (options.read_bandwidth_kbit == 0 ? 0.0 : static_cast<double>(result.read_payload_bytes) / R::bandwidth_bytes_per_second(options.read_bandwidth_kbit))
                 << ',' << (options.write_bandwidth_kbit == 0 ? 0.0 : static_cast<double>(options.chunk_bytes) / R::bandwidth_bytes_per_second(options.write_bandwidth_kbit));
            for (const auto& values : {gather, sum, maximum, assemble, compute, write, server_write, sync, total}) append_stats(*out, summarize(values));
            *out << ',' << (options.keep_files ? "true" : "false") << ',' << csv_escape(run_dir.string()) << ",warm_page_cache_uncontrolled,"
                 << csv_escape("99 bounded concurrent helper range RPCs through loopback serialization and storage reads; independent aggregate read/write application-payload pacing is inside timed gather/write/total intervals; bulk compute; one replacement write RPC; excludes generation, server startup, channel readiness, planning, request construction, and full comparison") << '\n';
        }
        if (file) file.close();
        if (!options.keep_files) fs::remove_all(run_dir);
        return 0;
    } catch (...) {
        std::cerr << "Failure preserved run directory for investigation: " << run_dir << '\n';
        throw;
    }
}
}  // namespace

int main(int argc, char** argv) {
    try { return run(parse_options(argc, argv)); }
    catch (const std::exception& error) { std::cerr << "wise_code_rpc_repair_benchmark: " << error.what() << "\nUse --help for usage.\n"; return 2; }
}
