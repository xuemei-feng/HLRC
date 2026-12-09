#include "wise_code/reference_codec.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace S = W::SingleRepair;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    fs::path work_dir;
    std::size_t chunk_bytes = 16777216U;
    std::vector<std::size_t> lost{0U, 4U};
    std::size_t warmup = 2U;
    std::size_t iterations = 10U;
    S::BulkRecoveryKernel compute_kernel = S::BulkRecoveryKernel::Simd;
    std::size_t compute_workers = 16U;
    std::string output = "-";
    bool keep_files = false;
    bool sync_write = true;
};

class FileDescriptor {
public:
    FileDescriptor() = default;
    explicit FileDescriptor(int value) : value_(value) {}
    ~FileDescriptor() { if (value_ >= 0) ::close(value_); }
    FileDescriptor(const FileDescriptor&) = delete;
    FileDescriptor& operator=(const FileDescriptor&) = delete;
    FileDescriptor(FileDescriptor&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    FileDescriptor& operator=(FileDescriptor&& other) noexcept {
        if (this != &other) {
            if (value_ >= 0) ::close(value_);
            value_ = other.value_;
            other.value_ = -1;
        }
        return *this;
    }
    int get() const noexcept { return value_; }
private:
    int value_ = -1;
};

struct Range { std::size_t first; std::size_t count; };
struct HelperBuffer {
    std::size_t chunk;
    std::vector<std::size_t> subchunks;
    std::vector<std::uint8_t> bytes;
};
struct Sample {
    double read_seconds;
    double compute_seconds;
    double write_seconds;
    double sync_seconds;
    double total_seconds;
};
struct StageStats {
    double mean;
    double median;
    double p95;
    double p99;
    double minimum;
    double maximum;
};
struct LostResult {
    std::size_t lost;
    S::RepairPlan plan;
    S::BulkWorkEstimate work;
    std::size_t siblings;
    std::size_t merged_ranges;
    std::size_t read_operations;
    std::size_t actual_read;
    std::size_t recovered_write;
    std::vector<Sample> samples;
};

void help(std::ostream& out) {
    out << "Usage: wise_code_file_repair_benchmark --work-dir PATH [options]\n"
        << "  --artifact PATH          Coefficient artifact (default: official artifact)\n"
        << "  --work-dir PATH          Existing caller-owned parent directory (required)\n"
        << "  --chunk-bytes N          Bytes per chunk, positive and divisible by 32 (default: 16777216)\n"
        << "  --lost all|INDEX|LIST    Lost chunks, comma-separated without duplicates (default: 0,4)\n"
        << "  --warmup N               Paired warmup rounds, may be zero (default: 2)\n"
        << "  --iterations N           Measured paired rounds, positive (default: 10)\n"
        << "  --compute-kernel KERNEL   scalar|optimized|simd-shift|simd (default: simd)\n"
        << "  --compute-workers N       Recovery workers (default: 16)\n"
        << "  --output PATH|-          CSV destination (default: stdout)\n"
        << "  --keep-files             Keep the unique run directory after success\n"
        << "  --sync-write BOOL        Include fdatasync after write (default: true)\n"
        << "  --help                   Show this help\n";
}

std::size_t parse_size(const std::string& text, const std::string& option) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option + " requires a non-negative integer");
    std::size_t used = 0U;
    unsigned long long value = 0U;
    try { value = std::stoull(text, &used); }
    catch (const std::exception&) { throw std::invalid_argument(option + " requires a non-negative integer"); }
    if (used != text.size() || value > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument(option + " requires a valid integer");
    }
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
        const auto lost = parse_size(token, "--lost");
        if (lost >= W::Structure::kN) throw std::invalid_argument("--lost indices must be in 0..99");
        if (!seen.insert(lost).second) throw std::invalid_argument("--lost contains a duplicate index");
        result.push_back(lost);
        if (comma == std::string::npos) break;
        begin = comma + 1U;
    }
    return result;
}

bool parse_bool(const std::string& value, const std::string& option) {
    if (value == "true" || value == "1") return true;
    if (value == "false" || value == "0") return false;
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
        else if (argument == "--compute-kernel") {
            if (value == "scalar") options.compute_kernel = S::BulkRecoveryKernel::Scalar;
            else if (value == "optimized") options.compute_kernel = S::BulkRecoveryKernel::Optimized;
            else if (value == "simd-shift") options.compute_kernel = S::BulkRecoveryKernel::SimdShift;
            else if (value == "simd") options.compute_kernel = S::BulkRecoveryKernel::Simd;
            else throw std::invalid_argument("--compute-kernel must be scalar, optimized, simd-shift, or simd");
        }
        else if (argument == "--compute-workers") options.compute_workers = parse_size(value, argument);
        else if (argument == "--output") options.output = value;
        else if (argument == "--sync-write") options.sync_write = parse_bool(value, argument);
        else throw std::invalid_argument("unknown option: " + argument);
    }
    if (options.work_dir.empty()) throw std::invalid_argument("--work-dir is required");
    if (options.chunk_bytes == 0U || options.chunk_bytes % 32U != 0U) {
        throw std::invalid_argument("--chunk-bytes must be positive and divisible by 32");
    }
    if (options.iterations == 0U) throw std::invalid_argument("--iterations must be greater than zero");
    if (options.warmup > std::numeric_limits<std::size_t>::max() - options.iterations) {
        throw std::invalid_argument("warmup plus iterations overflows size_t");
    }
    if (options.compute_workers == 0U) throw std::invalid_argument("--compute-workers must be greater than zero");
    if (options.output.empty()) throw std::invalid_argument("--output must not be empty");
    return options;
}

FileDescriptor open_file(const fs::path& path, int flags, mode_t mode = 0) {
    const int fd = mode == 0 ? ::open(path.c_str(), flags) : ::open(path.c_str(), flags, mode);
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "open " + path.string());
    return FileDescriptor(fd);
}

void write_exact(int fd, const std::uint8_t* data, std::size_t size, std::size_t& calls) {
    std::size_t done = 0U;
    while (done < size) {
        const ssize_t result = ::write(fd, data + done, size - done);
        ++calls;
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::system_error(result < 0 ? errno : EIO, std::generic_category(), "write");
        done += static_cast<std::size_t>(result);
    }
}

std::size_t pread_exact(int fd, std::uint8_t* data, std::size_t size, std::uint64_t offset,
                        std::size_t& calls) {
    std::size_t done = 0U;
    while (done < size) {
        const ssize_t result = ::pread(fd, data + done, size - done, static_cast<off_t>(offset + done));
        ++calls;
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) throw std::system_error(result < 0 ? errno : EIO, std::generic_category(), "pread");
        done += static_cast<std::size_t>(result);
    }
    return done;
}

std::vector<Range> merge_ranges(const std::vector<std::size_t>& subchunks) {
    std::vector<Range> ranges;
    for (const auto subchunk : subchunks) {
        if (!ranges.empty() && ranges.back().first + ranges.back().count == subchunk) ++ranges.back().count;
        else ranges.push_back({subchunk, 1U});
    }
    return ranges;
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
    return chunk_path(run, lost).parent_path() / (chunk_name(lost) + ".replacement");
}

fs::path create_run_directory(const fs::path& work_dir) {
    if (!fs::exists(work_dir) || !fs::is_directory(work_dir)) {
        throw std::invalid_argument("--work-dir must name an existing directory");
    }
    std::string pattern = (fs::absolute(work_dir) / "wise_code_phase2a_XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    char* result = ::mkdtemp(buffer.data());
    if (result == nullptr) throw std::system_error(errno, std::generic_category(), "mkdtemp");
    return fs::path(result);
}

C::CodewordChunks make_template(const std::string& artifact) {
    C::Encoder encoder(artifact);
    C::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk) {
            data[chunk][subchunk] = static_cast<W::GF16::Element>(
                (chunk * 811U + subchunk * 4051U + 0x2345U) & 0xFFFFU);
        }
    }
    const auto parity = encoder.encode(data);
    C::CodewordChunks result{};
    std::copy(data.begin(), data.end(), result.begin());
    std::copy(parity.begin(), parity.end(), result.begin() + W::Structure::kK);
    return result;
}

void generate_files(const fs::path& run, std::size_t chunk_bytes,
                    const C::CodewordChunks& codeword) {
    const std::size_t subchunk_bytes = chunk_bytes / W::Structure::kAlpha;
    std::vector<std::uint8_t> buffer(subchunk_bytes);
    for (std::size_t chunk = 0; chunk < W::Structure::kN; ++chunk) {
        const auto path = chunk_path(run, chunk);
        fs::create_directories(path.parent_path());
        auto fd = open_file(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
        std::size_t calls = 0U;
        for (std::size_t subchunk = 0; subchunk < W::Structure::kAlpha; ++subchunk) {
            const auto value = codeword[chunk][subchunk];
            for (std::size_t offset = 0; offset < buffer.size(); offset += 2U) {
                buffer[offset] = static_cast<std::uint8_t>(value >> 8U);
                buffer[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
            }
            write_exact(fd.get(), buffer.data(), buffer.size(), calls);
        }
    }
}

void compare_files(const fs::path& lhs, const fs::path& rhs, std::size_t expected_size) {
    auto left = open_file(lhs, O_RDONLY);
    auto right = open_file(rhs, O_RDONLY);
    constexpr std::size_t kBlock = 65536U;
    std::vector<std::uint8_t> a(kBlock), b(kBlock);
    std::size_t offset = 0U;
    std::size_t calls = 0U;
    while (offset < expected_size) {
        const auto size = std::min(kBlock, expected_size - offset);
        pread_exact(left.get(), a.data(), size, offset, calls);
        pread_exact(right.get(), b.data(), size, offset, calls);
        if (!std::equal(a.begin(), a.begin() + size, b.begin())) {
            throw std::runtime_error("full recovered-file comparison failed");
        }
        offset += size;
    }
}

StageStats summarize(std::vector<double> values) {
    if (values.empty()) throw std::logic_error("cannot summarize empty samples");
    std::sort(values.begin(), values.end());
    const auto rank = [&](double quantile) {
        const auto one_based = static_cast<std::size_t>(std::ceil(quantile * values.size()));
        return values[std::max<std::size_t>(1U, one_based) - 1U];
    };
    double sum = 0.0;
    for (const auto value : values) sum += value;
    return {sum / values.size(), rank(0.50), rank(0.95), rank(0.99), values.front(), values.back()};
}

std::string csv_escape(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string result = "\"";
    for (char c : value) result += c == '\"' ? "\"\"" : std::string(1U, c);
    return result + "\"";
}

Sample execute_once(const Options& options, const fs::path& run_dir, const S::Repairer& repairer,
                    LostResult& result) {
    const std::size_t subchunk_bytes = options.chunk_bytes / W::Structure::kAlpha;
    const std::size_t symbols_per_subchunk = subchunk_bytes / W::GF16::kSerializedElementSize;
    std::vector<FileDescriptor> descriptors(W::Structure::kN);
    for (std::size_t chunk = 0; chunk < W::Structure::kN; ++chunk) {
        if (chunk != result.lost) descriptors[chunk] = open_file(chunk_path(run_dir, chunk), O_RDONLY);
    }
    auto replacement = open_file(replacement_path(run_dir, result.lost), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    std::vector<HelperBuffer> buffers;
    buffers.reserve(result.plan.helpers.size());
    for (const auto& helper : result.plan.helpers) {
        buffers.push_back({helper.chunk, helper.subchunks,
                           std::vector<std::uint8_t>(helper.subchunks.size() * subchunk_bytes)});
    }
    std::size_t read_operations = 0U;
    std::size_t actual_read = 0U;
    const auto total_begin = Clock::now();
    for (auto& buffer : buffers) {
        std::size_t destination = 0U;
        for (const auto& range : merge_ranges(buffer.subchunks)) {
            const std::size_t bytes = range.count * subchunk_bytes;
            actual_read += pread_exact(descriptors[buffer.chunk].get(), buffer.bytes.data() + destination,
                                       bytes, range.first * subchunk_bytes, read_operations);
            destination += bytes;
        }
    }
    const auto read_end = Clock::now();
    const auto recovered = repairer.recover_bulk_bytes_with_reader(
        result.lost, symbols_per_subchunk,
        [&](std::size_t chunk, std::size_t subchunk) -> S::BulkByteView {
            if (chunk == result.lost) throw std::logic_error("bulk reader requested lost source");
            const auto helper = std::find_if(buffers.begin(), buffers.end(),
                [&](const HelperBuffer& value) { return value.chunk == chunk; });
            if (helper == buffers.end()) throw std::logic_error("bulk reader requested unknown helper");
            const auto position = std::lower_bound(helper->subchunks.begin(), helper->subchunks.end(), subchunk);
            if (position == helper->subchunks.end() || *position != subchunk) {
                throw std::logic_error("bulk reader requested unknown subchunk");
            }
            const auto index = static_cast<std::size_t>(position - helper->subchunks.begin());
            return {helper->bytes.data() + index * subchunk_bytes, subchunk_bytes};
        }, {options.compute_kernel, options.compute_workers});
    const auto compute_end = Clock::now();
    std::size_t write_calls = 0U;
    write_exact(replacement.get(), recovered.data(), recovered.size(), write_calls);
    const auto write_end = Clock::now();
    if (options.sync_write && ::fdatasync(replacement.get()) != 0) {
        throw std::system_error(errno, std::generic_category(), "fdatasync");
    }
    const auto sync_end = Clock::now();
    const std::size_t expected_read = result.plan.total_elements * subchunk_bytes;
    if (actual_read != expected_read || recovered.size() != options.chunk_bytes) {
        throw std::runtime_error("per-round byte counts do not match the repair plan");
    }
    if (result.read_operations == 0U) {
        result.read_operations = read_operations;
        result.actual_read = actual_read;
        result.recovered_write = recovered.size();
    } else if (result.read_operations != read_operations || result.actual_read != actual_read ||
               result.recovered_write != recovered.size()) {
        throw std::runtime_error("per-round read operations or byte counts changed");
    }
    compare_files(replacement_path(run_dir, result.lost), chunk_path(run_dir, result.lost), options.chunk_bytes);
    const auto seconds = [](Clock::time_point begin, Clock::time_point end) {
        return std::chrono::duration<double>(end - begin).count();
    };
    return {seconds(total_begin, read_end), seconds(read_end, compute_end),
            seconds(compute_end, write_end), seconds(write_end, sync_end),
            seconds(total_begin, sync_end)};
}

void append_stats(std::ostream& out, const StageStats& stats) {
    out << ',' << stats.mean << ',' << stats.median << ',' << stats.p95 << ',' << stats.p99
        << ',' << stats.minimum << ',' << stats.maximum;
}

int run(const Options& options) {
    const auto run_dir = create_run_directory(options.work_dir);
    try {
        std::cerr << "Generating one valid template-expanded stripe in " << run_dir << '\n';
        generate_files(run_dir, options.chunk_bytes, make_template(options.artifact));
        S::Repairer repairer(options.artifact);
        std::vector<LostResult> results;
        results.reserve(options.lost.size());
        for (const auto lost : options.lost) {
            auto plan = repairer.plan(lost);
            auto work = repairer.bulk_work_estimate(lost);
            if (work.planned_inputs != plan.total_elements) {
                throw std::logic_error("bulk work estimate does not match repair plan");
            }
            std::size_t siblings = 0U;
            std::size_t merged_ranges = 0U;
            for (const auto& helper : plan.helpers) {
                if (helper.chunk % W::Structure::kNMsr == lost % W::Structure::kNMsr) ++siblings;
                merged_ranges += merge_ranges(helper.subchunks).size();
            }
            results.push_back({lost, std::move(plan), work, siblings, merged_ranges, 0U, 0U, 0U, {}});
        }
        const std::size_t rounds = options.warmup + options.iterations;
        for (std::size_t round = 0; round < rounds; ++round) {
            std::cerr << "Running " << (round < options.warmup ? "warmup" : "measured")
                      << " round " << (round + 1U) << '/' << rounds << '\n';
            for (std::size_t position = 0; position < results.size(); ++position) {
                const auto index = round % 2U == 0U ? position : results.size() - 1U - position;
                const auto sample = execute_once(options, run_dir, repairer, results[index]);
                if (round >= options.warmup) results[index].samples.push_back(sample);
            }
        }

        std::ofstream file;
        std::ostream* out = &std::cout;
        if (options.output != "-") {
            file.open(options.output, std::ios::out | std::ios::trunc);
            if (!file) throw std::runtime_error("cannot open output file: " + options.output);
            out = &file;
        }
        *out << "lost_chunk,residue,chunk_bytes,subchunk_bytes,sibling_helpers,nonsibling_helpers,"
                "planned_subchunks,merged_ranges,read_operations,logical_payload_bytes,actual_storage_read_bytes,"
                "recovered_write_bytes,recovery_coefficients_total,recovery_coefficients_nonzero,"
                "gf_multiply_adds_per_symbol,gf_multiply_adds_per_chunk,compute_kernel,compute_kernel_requested,compute_kernel_effective,compute_workers,warmup,iterations,sample_count,order_policy,"
                "read_seconds_mean,read_seconds_median,read_seconds_p95,read_seconds_p99,read_seconds_min,read_seconds_max,"
                "compute_seconds_mean,compute_seconds_median,compute_seconds_p95,compute_seconds_p99,compute_seconds_min,compute_seconds_max,"
                "write_seconds_mean,write_seconds_median,write_seconds_p95,write_seconds_p99,write_seconds_min,write_seconds_max,"
                "sync_seconds_mean,sync_seconds_median,sync_seconds_p95,sync_seconds_p99,sync_seconds_min,sync_seconds_max,"
                "total_seconds_mean,total_seconds_median,total_seconds_p95,total_seconds_p99,total_seconds_min,total_seconds_max,"
                "files_kept,run_directory,cache_mode,measured_scope\n";
        *out << std::fixed << std::setprecision(9);
        for (const auto& result : results) {
            const std::size_t subchunk_bytes = options.chunk_bytes / W::Structure::kAlpha;
            const std::size_t logical_payload = result.plan.total_elements * subchunk_bytes;
            constexpr auto maximum = std::numeric_limits<std::size_t>::max();
            if (result.work.planned_inputs > maximum / W::Structure::kAlpha ||
                result.work.gf_multiply_adds_per_symbol_lane > maximum / (subchunk_bytes / 2U)) {
                throw std::overflow_error("work metric overflows size_t");
            }
            const std::size_t coefficients_total = result.work.planned_inputs * W::Structure::kAlpha;
            const std::size_t multiply_adds_chunk =
                result.work.gf_multiply_adds_per_symbol_lane * (subchunk_bytes / 2U);
            std::vector<double> read, compute, write, sync, total;
            for (const auto& sample : result.samples) {
                read.push_back(sample.read_seconds);
                compute.push_back(sample.compute_seconds);
                write.push_back(sample.write_seconds);
                sync.push_back(sample.sync_seconds);
                total.push_back(sample.total_seconds);
            }
            *out << result.lost << ',' << result.lost % W::Structure::kNMsr << ',' << options.chunk_bytes << ','
                 << subchunk_bytes << ',' << result.siblings << ',' << result.plan.helpers.size() - result.siblings << ','
                 << result.plan.total_elements << ',' << result.merged_ranges << ',' << result.read_operations << ','
                 << logical_payload << ',' << result.actual_read << ',' << result.recovered_write << ','
                 << coefficients_total << ',' << result.work.nonzero_recovery_coefficients << ','
                 << result.work.gf_multiply_adds_per_symbol_lane << ',' << multiply_adds_chunk << ','
                 << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ','
                 << S::bulk_recovery_kernel_name(options.compute_kernel) << ','
                 << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(options.compute_kernel)) << ','
                 << options.compute_workers << ',' << options.warmup << ',' << options.iterations << ',' << result.samples.size()
                 << ",alternating_forward_reverse";
            append_stats(*out, summarize(read));
            append_stats(*out, summarize(compute));
            append_stats(*out, summarize(write));
            append_stats(*out, summarize(sync));
            append_stats(*out, summarize(total));
            *out << ',' << (options.keep_files ? "true" : "false") << ',' << csv_escape(run_dir.string())
                 << ",warm_page_cache_uncontrolled,"
                 << csv_escape("repeated paired healthy pread through replacement write and optional fdatasync; excludes generation, planning, descriptor open, replacement truncate, and full comparison") << '\n';
        }
        if (file) file.close();
        if (!options.keep_files) fs::remove_all(run_dir);
        std::cerr << "All paired recoveries and full comparisons succeeded; "
                  << (options.keep_files ? "files kept" : "tool run directory removed") << '\n';
        return 0;
    } catch (...) {
        std::cerr << "Failure preserved run directory for investigation: " << run_dir << '\n';
        throw;
    }
}
}  // namespace

int main(int argc, char** argv) {
    try { return run(parse_options(argc, argv)); }
    catch (const std::exception& error) {
        std::cerr << "wise_code_file_repair_benchmark: " << error.what() << "\nUse --help for usage.\n";
        return 2;
    }
}
