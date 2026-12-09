#include "wise_code/reference_codec.h"
#include "wise_code/rpc_repair.h"
#include "wise_code/single_repair.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace S = W::SingleRepair;
namespace R = W::RpcRepair;
namespace P = wise_code_repair_proto;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
namespace {
constexpr std::size_t kChunkCount = 100;
struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    fs::path work;
    std::size_t chunk = 16777216, workers = 16, compute_workers = 16;
    S::BulkRecoveryKernel compute_kernel = S::BulkRecoveryKernel::Simd;
    std::uint32_t failed = 7, replacements[2]{100, 101};
    std::uint64_t deadline = 60000;
    std::uint64_t read_bandwidth_kbit = R::kDefaultBandwidthKbitPerSecond;
    std::uint64_t write_bandwidth_kbit = R::kDefaultBandwidthKbitPerSecond;
    std::optional<std::uint64_t> inject;
    bool sync = false, keep = false;
    std::string output = "-";
};
class Fd {
public:
    explicit Fd(int value) : value_(value) {}
    ~Fd() { if (value_ >= 0) ::close(value_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) { if (value_ >= 0) ::close(value_); value_ = other.value_; other.value_ = -1; }
        return *this;
    }
    int get() const { return value_; }
private:
    int value_ = -1;
};
Fd open_file(const fs::path& path, int flags, mode_t mode = 0) {
    const int value = mode ? ::open(path.c_str(), flags, mode) : ::open(path.c_str(), flags);
    if (value < 0) throw std::system_error(errno, std::generic_category(), "open " + path.string());
    return Fd(value);
}
void write_all(int fd, const std::uint8_t* data, std::size_t size) {
    while (size) { const auto result = ::write(fd, data, size); if (result < 0 && errno == EINTR) continue; if (result <= 0) throw std::system_error(errno, std::generic_category(), "write"); data += result; size -= result; }
}
std::size_t number(const std::string& text, const std::string& option) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option);
    std::size_t used = 0; const auto value = std::stoull(text, &used);
    if (used != text.size()) throw std::invalid_argument(option);
    return value;
}
bool boolean(const std::string& text) { if (text == "true" || text == "1") return true; if (text == "false" || text == "0") return false; throw std::invalid_argument("boolean required"); }
void help() { std::cout << "Usage: wise_code_node_repair_benchmark --work-dir PATH [options]\n  --artifact PATH\n  --chunk-bytes N (default: 16777216)\n  --failed-node N\n  --replacement-nodes N,N\n  --rpc-workers N\n  --compute-kernel scalar|optimized|simd-shift|simd\n  --compute-workers N\n  --sync-write BOOL\n  --rpc-deadline-ms N\n  --read-bandwidth-kbit N (0 is unlimited; default: 2097152)\n  --write-bandwidth-kbit N (0 is unlimited; default: 2097152)\n  --inject-failure-stripe N\n  --output PATH|-\n  --keep-files\n"; }
Options parse(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") { help(); std::exit(0); }
        if (argument == "--keep-files") { options.keep = true; continue; }
        if (++i >= argc) throw std::invalid_argument("missing " + argument);
        const std::string value = argv[i];
        if (argument == "--artifact") options.artifact = value;
        else if (argument == "--work-dir") options.work = value;
        else if (argument == "--chunk-bytes") options.chunk = number(value, argument);
        else if (argument == "--failed-node") options.failed = number(value, argument);
        else if (argument == "--rpc-workers") options.workers = number(value, argument);
        else if (argument == "--compute-workers") options.compute_workers = number(value, argument);
        else if (argument == "--compute-kernel") { if (value == "scalar") options.compute_kernel = S::BulkRecoveryKernel::Scalar; else if (value == "optimized") options.compute_kernel = S::BulkRecoveryKernel::Optimized; else if (value == "simd-shift") options.compute_kernel = S::BulkRecoveryKernel::SimdShift; else if (value == "simd") options.compute_kernel = S::BulkRecoveryKernel::Simd; else throw std::invalid_argument("--compute-kernel must be scalar, optimized, simd-shift, or simd"); }
        else if (argument == "--rpc-deadline-ms") options.deadline = number(value, argument);
        else if (argument == "--read-bandwidth-kbit") options.read_bandwidth_kbit = number(value, argument);
        else if (argument == "--write-bandwidth-kbit") options.write_bandwidth_kbit = number(value, argument);
        else if (argument == "--sync-write") options.sync = boolean(value);
        else if (argument == "--inject-failure-stripe") options.inject = number(value, argument);
        else if (argument == "--output") options.output = value;
        else if (argument == "--replacement-nodes") { const auto comma = value.find(','); if (comma == std::string::npos) throw std::invalid_argument(argument); options.replacements[0] = number(value.substr(0, comma), argument); options.replacements[1] = number(value.substr(comma + 1), argument); }
        else throw std::invalid_argument("unknown " + argument);
    }
    if (options.work.empty() || !fs::is_directory(options.work)) throw std::invalid_argument("--work-dir required and existing");
    if (!options.chunk || options.chunk % 32 || options.chunk > 32U * 1024U * 1024U || !options.workers || !options.compute_workers || !options.deadline || options.replacements[0] == options.replacements[1]) throw std::invalid_argument("invalid options");
    if (options.inject && *options.inject > 1) throw std::invalid_argument("injected stripe must be 0 or 1");
    return options;
}
fs::path create_run(const fs::path& work) { std::string pattern = (fs::absolute(work) / "wise_code_phase2c_XXXXXX").string(); std::vector<char> data(pattern.begin(), pattern.end()); data.push_back(0); char* result = ::mkdtemp(data.data()); if (!result) throw std::system_error(errno, std::generic_category(), "mkdtemp"); return result; }
C::CodewordChunks codeword(const std::string& artifact, std::uint64_t stripe) {
    C::Encoder encoder(artifact); C::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) for (std::size_t sub = 0; sub < data[chunk].size(); ++sub) data[chunk][sub] = (chunk * 811 + sub * 4051 + 0x2345 + stripe * 977) & 0xffff;
    const auto parity = encoder.encode(data); C::CodewordChunks result{}; std::copy(data.begin(), data.end(), result.begin()); std::copy(parity.begin(), parity.end(), result.begin() + W::Structure::kK); return result;
}
std::uint32_t node_for(std::uint64_t stripe, std::uint32_t chunk, std::uint32_t failed) { std::uint32_t node = chunk; if ((stripe == 0 && chunk == 0) || (stripe == 1 && chunk == 4)) node = failed; else if (node == failed) node = 107 + stripe; else if (node == 100 || node == 101) node += 110; return node; }
void generate(const fs::path& run, const Options& options, const std::shared_ptr<R::PlacementCatalog>& catalog) {
    const auto subchunk_bytes = options.chunk / W::Structure::kAlpha; std::vector<std::uint8_t> buffer(subchunk_bytes);
    for (std::uint64_t stripe = 0; stripe < 2; ++stripe) { const auto encoded = codeword(options.artifact, stripe); for (std::uint32_t chunk = 0; chunk < kChunkCount; ++chunk) { const auto node = node_for(stripe, chunk, options.failed); const auto relative = R::placement_relative_path(node, stripe, chunk); catalog->add({stripe, chunk, node, relative, 1, R::PlacementState::Healthy}); const auto path = run / relative; fs::create_directories(path.parent_path()); auto file = open_file(path, O_WRONLY | O_CREAT | O_EXCL, 0644); for (std::size_t sub = 0; sub < W::Structure::kAlpha; ++sub) { const auto value = encoded[chunk][sub]; for (std::size_t offset = 0; offset < buffer.size(); offset += 2) { buffer[offset] = value >> 8; buffer[offset + 1] = value; } write_all(file.get(), buffer.data(), buffer.size()); } } }
    catalog->validate();
}
struct Range { std::size_t first, count; };
std::vector<Range> merge_ranges(const std::vector<std::size_t>& subchunks) { std::vector<Range> result; for (const auto sub : subchunks) { if (!result.empty() && result.back().first + result.back().count == sub) ++result.back().count; else result.push_back({sub, 1}); } return result; }
struct Result {
    bool ok = false, write_attempted = false, write_succeeded = false;
    std::string error;
    std::size_t attempted_reads = 0, successful_reads = 0;
    std::size_t received_payload = 0, storage_read = 0, read_operations = 0;
    std::size_t committed_payload = 0, reply_bytes = 0;
    std::size_t planned_request_bytes = 0, attempted_request_bytes = 0;
    double gather = 0, compute = 0, write = 0, verify = 0, commit = 0;
};
void compare(const fs::path& lhs, const fs::path& rhs, std::size_t size) { std::ifstream left(lhs, std::ios::binary), right(rhs, std::ios::binary); std::vector<char> a(65536), b(65536); while (size) { const auto count = std::min(size, a.size()); left.read(a.data(), count); right.read(b.data(), count); if (!left || !right || !std::equal(a.begin(), a.begin() + count, b.begin())) throw std::runtime_error("replacement verification failed"); size -= count; } }
Result repair_stripe(const Options& options, const R::PlacementRecord& lost, const std::shared_ptr<R::PlacementCatalog>& catalog, R::EmbeddedServer& server, const std::shared_ptr<grpc::Channel>& channel, const S::Repairer& repairer) {
    Result result;
    try {
        const auto stripe = lost.stripe_id; const auto replacement = options.replacements[stripe]; const auto attempt = "stripe" + std::to_string(stripe) + "_attempt1";
        server.service().begin_attempt(stripe, lost.chunk_index, replacement, attempt);
        const auto plan = repairer.plan(lost.chunk_index); const auto subchunk_bytes = options.chunk / W::Structure::kAlpha;
        std::vector<P::ReadRangesRequest> requests;
        for (const auto& helper : plan.helpers) { const auto placement = catalog->get(stripe, helper.chunk); if (placement.node_id == options.failed) throw std::logic_error("failed node selected as helper"); P::ReadRangesRequest request; request.set_stripe_id(stripe); request.set_chunk_index(helper.chunk); request.set_logical_node_id(placement.node_id); for (const auto& range : merge_ranges(helper.subchunks)) { auto* output = request.add_ranges(); output->set_offset(range.first * subchunk_bytes); output->set_length(range.count * subchunk_bytes); } result.planned_request_bytes += request.ByteSizeLong(); requests.push_back(std::move(request)); }
        std::vector<P::ReadRangesReply> replies(requests.size());
        std::vector<std::uint8_t> succeeded(requests.size(), 0);
        std::atomic<std::size_t> next{0}, attempted{0}, successful{0}, attempted_request_bytes{0};
        std::atomic<bool> failed{false};
        std::mutex error_mutex;
        std::exception_ptr error;
        const auto gather_begin = Clock::now();
        std::vector<std::future<void>> futures;
        for (std::size_t worker = 0; worker < std::min(options.workers, requests.size()); ++worker) {
            futures.push_back(std::async(std::launch::async, [&] {
                auto stub = P::WiseCodeRepairService::NewStub(channel);
                while (!failed.load()) {
                    const auto index = next.fetch_add(1);
                    if (index >= requests.size() || failed.load()) return;
                    attempted.fetch_add(1);
                    attempted_request_bytes.fetch_add(requests[index].ByteSizeLong());
                    grpc::ClientContext context;
                    R::set_deadline(context, options.deadline);
                    const auto status = stub->ReadRanges(&context, requests[index], &replies[index]);
                    if (!status.ok()) {
                        failed.store(true);
                        std::lock_guard<std::mutex> lock(error_mutex);
                        if (!error) error = std::make_exception_ptr(std::runtime_error(status.error_message()));
                        return;
                    }
                    succeeded[index] = 1;
                    successful.fetch_add(1);
                }
            }));
        }
        for (auto& future : futures) future.get();
        result.attempted_reads = attempted.load();
        result.successful_reads = successful.load();
        result.attempted_request_bytes = attempted_request_bytes.load();
        result.gather = std::chrono::duration<double>(Clock::now() - gather_begin).count();
        struct Buffer { std::size_t chunk; std::vector<std::size_t> subchunks; std::vector<std::uint8_t> bytes; }; std::vector<Buffer> buffers;
        for (std::size_t index = 0; index < replies.size(); ++index) if (succeeded[index]) { const auto& request = requests[index]; const auto& reply = replies[index]; if (reply.logical_node_id() != request.logical_node_id() || reply.chunk_index() != request.chunk_index() || reply.payloads_size() != request.ranges_size()) throw std::runtime_error("helper reply identity or range count mismatch"); Buffer buffer{request.chunk_index(), plan.helpers[index].subchunks, {}}; std::size_t expected = 0; for (int range = 0; range < reply.payloads_size(); ++range) { if (reply.payloads(range).size() != request.ranges(range).length()) throw std::runtime_error("helper payload length mismatch"); expected += request.ranges(range).length(); buffer.bytes.insert(buffer.bytes.end(), reply.payloads(range).begin(), reply.payloads(range).end()); } if (reply.storage_read_bytes() != expected || reply.read_operations() == 0) throw std::runtime_error("helper storage accounting mismatch"); result.received_payload += expected; result.storage_read += reply.storage_read_bytes(); result.read_operations += reply.read_operations(); result.reply_bytes += reply.ByteSizeLong(); buffers.push_back(std::move(buffer)); }
        if (error) std::rethrow_exception(error);
        if (result.successful_reads != requests.size()) throw std::runtime_error("missing successful helper replies");
        const auto compute_begin = Clock::now(); const auto recovered = repairer.recover_bulk_bytes_with_reader(lost.chunk_index, subchunk_bytes / 2, [&](std::size_t chunk, std::size_t subchunk) { const auto helper = std::find_if(buffers.begin(), buffers.end(), [&](const auto& value) { return value.chunk == chunk; }); if (helper == buffers.end()) throw std::runtime_error("missing helper buffer"); const auto position = std::lower_bound(helper->subchunks.begin(), helper->subchunks.end(), subchunk); if (position == helper->subchunks.end() || *position != subchunk) throw std::runtime_error("missing helper subchunk"); return S::BulkByteView{helper->bytes.data() + (position - helper->subchunks.begin()) * subchunk_bytes, subchunk_bytes}; }, {options.compute_kernel, options.compute_workers}); result.compute = std::chrono::duration<double>(Clock::now() - compute_begin).count();
        P::WriteReplacementRequest request; request.set_stripe_id(stripe); request.set_logical_node_id(lost.node_id); request.set_chunk_index(lost.chunk_index); request.set_replacement_node_id(replacement); request.set_attempt_id(attempt); request.set_sync_write(options.sync); request.set_data(recovered.data(), recovered.size()); P::WriteReplacementReply reply; grpc::ClientContext context; R::set_deadline(context, options.deadline); result.write_attempted = true; const auto write_begin = Clock::now(); const auto status = P::WiseCodeRepairService::NewStub(channel)->WriteReplacement(&context, request, &reply); result.write = std::chrono::duration<double>(Clock::now() - write_begin).count(); if (!status.ok() || !reply.ok() || reply.attempt_id() != attempt || reply.storage_write_bytes() != options.chunk) throw std::runtime_error("replacement write failed"); result.write_succeeded = true;
        const auto verify_begin = Clock::now(); compare(catalog->resolve(lost), reply.path(), options.chunk); result.verify = std::chrono::duration<double>(Clock::now() - verify_begin).count(); const auto commit_begin = Clock::now(); catalog->commit(stripe, lost.chunk_index, lost.node_id, lost.version, replacement, fs::relative(reply.path(), catalog->root()).string()); result.commit = std::chrono::duration<double>(Clock::now() - commit_begin).count(); result.committed_payload = result.received_payload; result.ok = true;
    } catch (const std::exception& error) { result.error = error.what(); }
    return result;
}
int run(const Options& options) {
    const auto run = create_run(options.work);
    try {
        auto catalog = std::make_shared<R::PlacementCatalog>(run); generate(run, options, catalog); R::ServiceConfig config; config.chunk_bytes = options.chunk; config.failed_nodes.insert(options.failed); config.replacement_nodes = {options.replacements[0], options.replacements[1]}; config.read_bandwidth_kbit = options.read_bandwidth_kbit; config.write_bandwidth_kbit = options.write_bandwidth_kbit;
        S::Repairer repairer(options.artifact); if (options.inject) { const auto stripe = *options.inject; const auto lost_chunk = stripe ? 4U : 0U; const auto plan = repairer.plan(lost_chunk); config.fail_reads.insert({stripe, catalog->get(stripe, plan.helpers.front().chunk).node_id}); const auto stale = catalog->root() / R::placement_relative_path(options.replacements[stripe], stripe, lost_chunk, true); fs::create_directories(stale.parent_path()); auto file = open_file(stale, O_WRONLY | O_CREAT | O_TRUNC, 0644); const std::string marker = "stale"; write_all(file.get(), reinterpret_cast<const std::uint8_t*>(marker.data()), marker.size()); }
        R::EmbeddedServer server(catalog, config); const auto channel = R::connect_loopback(server.address());
        const auto total_begin = Clock::now(); const auto lookup_begin = Clock::now(); const auto affected = catalog->query_node(options.failed); const auto lookup_seconds = std::chrono::duration<double>(Clock::now() - lookup_begin).count(); if (affected.size() != 2 || affected[0].stripe_id != 0 || affected[0].chunk_index != 0 || affected[1].stripe_id != 1 || affected[1].chunk_index != 4) throw std::runtime_error("failed-node placement invariant");
        std::vector<Result> results; for (const auto& lost : affected) results.push_back(repair_stripe(options, lost, catalog, server, channel, repairer)); const auto total_seconds = std::chrono::duration<double>(Clock::now() - total_begin).count();
        std::size_t succeeded_stripes = 0, attempted_reads = 0, successful_reads = 0, received = 0, storage = 0, committed = 0, read_ops = 0, planned_request_bytes = 0, attempted_request_bytes = 0, reply_bytes = 0, write_attempted = 0, write_succeeded = 0; for (const auto& result : results) { succeeded_stripes += result.ok; attempted_reads += result.attempted_reads; successful_reads += result.successful_reads; received += result.received_payload; storage += result.storage_read; committed += result.committed_payload; read_ops += result.read_operations; planned_request_bytes += result.planned_request_bytes; attempted_request_bytes += result.attempted_request_bytes; reply_bytes += result.reply_bytes; write_attempted += result.write_attempted; write_succeeded += result.write_succeeded; }
        const int return_code = succeeded_stripes == 2 ? 0 : 3; const auto report = run / "placement_final.csv"; catalog->export_csv(report); std::ofstream file; std::ostream* output = &std::cout; if (options.output != "-") { file.open(options.output); if (!file) throw std::runtime_error("cannot open output"); output = &file; }
        *output << "affected_stripes,succeeded_stripes,failed_stripes,attempted_helper_read_rpc_count,successful_helper_read_rpc_count,write_rpc_attempted_count,write_rpc_success_count,total_attempted_rpc_count,failed_node_read_requests,received_logical_payload_bytes,committed_logical_payload_bytes,storage_read_bytes,read_reply_payload_bytes,write_payload_bytes,placement_updates,storage_read_operations,planned_request_serialized_bytes,attempted_request_serialized_bytes,read_reply_serialized_bytes,compute_kernel,compute_kernel_requested,compute_kernel_effective,compute_workers,read_bandwidth_kbit,read_bandwidth_bytes_per_second,write_bandwidth_kbit,write_bandwidth_bytes_per_second,theoretical_read_pacing_seconds,theoretical_write_pacing_seconds,placement_lookup_seconds,total_node_repair_seconds,run_directory,placement_report\n";
        *output << "2," << succeeded_stripes << ',' << 2 - succeeded_stripes << ',' << attempted_reads << ',' << successful_reads << ',' << write_attempted << ',' << write_succeeded << ',' << attempted_reads + write_attempted << ',' << server.service().failed_node_read_requests() << ',' << received << ',' << committed << ',' << storage << ',' << received << ',' << write_succeeded * options.chunk << ',' << succeeded_stripes << ',' << read_ops << ',' << planned_request_bytes << ',' << attempted_request_bytes << ',' << reply_bytes << ',' << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ','
                 << S::bulk_recovery_kernel_name(options.compute_kernel) << ','
                 << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ',' << options.compute_workers << ',' << options.read_bandwidth_kbit << ',' << R::bandwidth_bytes_per_second(options.read_bandwidth_kbit) << ',' << options.write_bandwidth_kbit << ',' << R::bandwidth_bytes_per_second(options.write_bandwidth_kbit) << ',' << std::fixed << std::setprecision(9) << (options.read_bandwidth_kbit == 0 ? 0.0 : static_cast<double>(received) / R::bandwidth_bytes_per_second(options.read_bandwidth_kbit)) << ',' << (options.write_bandwidth_kbit == 0 ? 0.0 : static_cast<double>(write_succeeded * options.chunk) / R::bandwidth_bytes_per_second(options.write_bandwidth_kbit)) << ',' << lookup_seconds << ',' << total_seconds << ',' << run.string() << ',' << report.string() << '\n';
        for (const auto& result : results) if (!result.ok) std::cerr << "stripe repair failed: " << result.error << '\n';
        if (!options.keep && return_code == 0) fs::remove_all(run);
        return return_code;
    } catch (...) { std::cerr << "Failure preserved run directory: " << run << '\n'; throw; }
}
}  // namespace
int main(int argc, char** argv) { try { return run(parse(argc, argv)); } catch (const std::exception& error) { std::cerr << "wise_code_node_repair_benchmark: " << error.what() << '\n'; return 2; } }
