#include "wise_code/reference_codec.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace S = W::SingleRepair;
using Clock = std::chrono::steady_clock;
volatile std::uint64_t benchmark_sink = 0U;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    std::size_t chunk_bytes = 16777216U;
    std::size_t warmup = 1U;
    std::size_t iterations = 3U;
    std::size_t lost = 0U;
    S::BulkRecoveryKernel compute_kernel = S::BulkRecoveryKernel::Simd;
    std::size_t compute_workers = 16U;
    std::string output = "-";
};
struct Timings { std::vector<double> microseconds; double total_seconds = 0.0; };
struct Statistics { double mean, median, p95, p99, minimum, maximum; };

void print_help(std::ostream& out) {
    out << "Usage: wise_code_codec_benchmark [options]\n"
        << "  --chunk-bytes N       Bytes per chunk (default: 16777216)\n"
        << "  --warmup N            Unmeasured operations (default: 1)\n"
        << "  --iterations N        Measured operations (default: 3)\n"
        << "  --lost N              Lost chunk index, 0..99 (default: 0)\n"
        << "  --compute-kernel NAME scalar|optimized|simd-shift|simd|simd-fused4|simd-fused8 (default: simd)\n"
        << "  --compute-workers N   Encode/decode workers (default: 16)\n"
        << "  --output PATH|-       CSV destination (default: stdout)\n"
        << "  --artifact PATH       Coefficient artifact\n"
        << "  --help                Show this help\n";
}
std::size_t parse_size(const std::string& text, const std::string& option, bool zero) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option + " requires a non-negative integer");
    std::size_t used = 0U; unsigned long long value = 0U;
    try { value = std::stoull(text, &used); } catch (...) { throw std::invalid_argument(option + " requires a non-negative integer"); }
    if (used != text.size() || value > std::numeric_limits<std::size_t>::max()) throw std::invalid_argument(option + " requires a valid integer");
    if (!zero && value == 0U) throw std::invalid_argument(option + " must be greater than zero");
    return static_cast<std::size_t>(value);
}
S::BulkRecoveryKernel parse_kernel(const std::string& value) {
    if (value == "scalar") return S::BulkRecoveryKernel::Scalar;
    if (value == "optimized") return S::BulkRecoveryKernel::Optimized;
    if (value == "simd-shift") return S::BulkRecoveryKernel::SimdShift;
    if (value == "simd") return S::BulkRecoveryKernel::Simd;
    if (value == "simd-fused4") return S::BulkRecoveryKernel::SimdFused4;
    if (value == "simd-fused8") return S::BulkRecoveryKernel::SimdFused8;
    throw std::invalid_argument("invalid --compute-kernel; see --help");
}
Options parse_options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--help") { print_help(std::cout); std::exit(0); }
        if (a.rfind("--", 0U) != 0U) throw std::invalid_argument("unexpected positional argument: " + a);
        if (++i >= argc) throw std::invalid_argument("missing value for " + a);
        std::string v = argv[i];
        if (a == "--chunk-bytes") o.chunk_bytes = parse_size(v, a, false);
        else if (a == "--warmup") o.warmup = parse_size(v, a, true);
        else if (a == "--iterations") o.iterations = parse_size(v, a, false);
        else if (a == "--lost") o.lost = parse_size(v, a, true);
        else if (a == "--compute-kernel") o.compute_kernel = parse_kernel(v);
        else if (a == "--compute-workers") o.compute_workers = parse_size(v, a, false);
        else if (a == "--output") o.output = v;
        else if (a == "--artifact") o.artifact = v;
        else throw std::invalid_argument("unknown option: " + a);
    }
    if (o.chunk_bytes == 0U || o.chunk_bytes % (W::Structure::kAlpha * W::GF16::kSerializedElementSize) != 0U)
        throw std::invalid_argument("--chunk-bytes must be a positive multiple of 32");
    if (o.lost >= W::Structure::kN) throw std::invalid_argument("--lost must be in 0..99");
    if (o.output.empty() || o.artifact.empty()) throw std::invalid_argument("paths must not be empty");
    return o;
}
Statistics statistics(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const auto rank = [&](double p) { return v[std::max<std::size_t>(1U, static_cast<std::size_t>(std::ceil(p * v.size()))) - 1U]; };
    return {std::accumulate(v.begin(), v.end(), 0.0) / v.size(), rank(.5), rank(.95), rank(.99), v.front(), v.back()};
}
std::vector<std::vector<std::uint8_t>> make_data(std::size_t chunk_bytes) {
    std::vector<std::vector<std::uint8_t>> data(W::Structure::kK, std::vector<std::uint8_t>(chunk_bytes));
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk)
        for (std::size_t i = 0; i < chunk_bytes; ++i) data[chunk][i] = static_cast<std::uint8_t>((chunk * 131U + i * 17U + (i >> 8U)) & 0xffU);
    return data;
}
C::BulkByteView data_view(const std::vector<std::vector<std::uint8_t>>& data, std::size_t subchunk_bytes,
                          std::size_t chunk, std::size_t subchunk) {
    return {data.at(chunk).data() + subchunk * subchunk_bytes, subchunk_bytes};
}
Timings benchmark_encode(const Options& o, const C::Encoder& encoder,
                         const std::vector<std::vector<std::uint8_t>>& data,
                         const C::ParityByteChunks& expected) {
    Timings t; t.microseconds.reserve(o.iterations); const auto subchunk_bytes = o.chunk_bytes / W::Structure::kAlpha;
    for (std::size_t i = 0; i < o.warmup + o.iterations; ++i) {
        const auto begin = Clock::now();
        auto result = encoder.encode_bulk_bytes_with_reader(subchunk_bytes / 2U,
            [&](std::size_t c, std::size_t s) { return data_view(data, subchunk_bytes, c, s); }, o.compute_workers);
        const auto end = Clock::now();
        if (result != expected) throw std::runtime_error("bulk encode result mismatch");
        benchmark_sink ^= result[i % result.size()][i % o.chunk_bytes];
        if (i >= o.warmup) { const double seconds = std::chrono::duration<double>(end - begin).count(); t.total_seconds += seconds; t.microseconds.push_back(seconds * 1e6); }
    }
    return t;
}
Timings benchmark_decode(const Options& o, const S::Repairer& repairer,
                         const std::vector<std::vector<std::uint8_t>>& chunks,
                         std::size_t subchunk_bytes) {
    Timings t; t.microseconds.reserve(o.iterations);
    for (std::size_t i = 0; i < o.warmup + o.iterations; ++i) {
        const auto begin = Clock::now();
        auto result = repairer.recover_bulk_bytes_with_reader(o.lost, subchunk_bytes / 2U,
            [&](std::size_t c, std::size_t s) { return S::BulkByteView{chunks.at(c).data() + s * subchunk_bytes, subchunk_bytes}; },
            {o.compute_kernel, o.compute_workers});
        const auto end = Clock::now();
        if (result != chunks[o.lost]) throw std::runtime_error("bulk decode result mismatch");
        benchmark_sink ^= result[i % result.size()];
        if (i >= o.warmup) { const double seconds = std::chrono::duration<double>(end - begin).count(); t.total_seconds += seconds; t.microseconds.push_back(seconds * 1e6); }
    }
    return t;
}
void write_row(std::ostream& out, const std::string& operation, const Options& o, const Timings& t,
               std::size_t payload, std::size_t helpers, const std::string& scope) {
    const auto s = statistics(t.microseconds);
    const double ops = static_cast<double>(o.iterations) / t.total_seconds;
    out << operation << ',' << W::Structure::kN << ',' << W::Structure::kK << ',' << o.lost << ','
        << o.chunk_bytes << ',' << o.compute_workers << ',' << S::bulk_recovery_kernel_name(o.compute_kernel) << ','
        << o.warmup << ',' << o.iterations << ',' << payload << ',' << helpers << ',' << std::fixed << std::setprecision(6)
        << s.mean << ',' << s.median << ',' << s.p95 << ',' << s.p99 << ',' << s.minimum << ',' << s.maximum << ','
        << ops << ',' << (static_cast<double>(payload) * ops / 1048576.0) << ',' << scope << ',';
    if (operation == "decode") {
        out << S::bulk_recovery_kernel_name(S::effective_bulk_recovery_kernel(o.compute_kernel));
    }
    out << ',';
    for (std::size_t i = 0; i < t.microseconds.size(); ++i) {
        if (i != 0U) out << ';';
        out << t.microseconds[i];
    }
    out << '\n';
}
int run(const Options& o) {
    C::Encoder encoder(o.artifact); S::Repairer repairer(o.artifact);
    auto data = make_data(o.chunk_bytes); const auto subchunk_bytes = o.chunk_bytes / W::Structure::kAlpha;
    const auto parity = encoder.encode_bulk_bytes_with_reader(subchunk_bytes / 2U,
        [&](std::size_t c, std::size_t s) { return data_view(data, subchunk_bytes, c, s); }, o.compute_workers);
    std::vector<std::vector<std::uint8_t>> chunks = data; chunks.insert(chunks.end(), parity.begin(), parity.end());
    const auto helper_bytes = repairer.plan(o.lost).total_elements * subchunk_bytes;
    const auto encode = benchmark_encode(o, encoder, data, parity);
    const auto decode = benchmark_decode(o, repairer, chunks, subchunk_bytes);
    std::ofstream file; std::ostream* out = &std::cout;
    if (o.output != "-") { file.open(o.output, std::ios::trunc); if (!file) throw std::runtime_error("cannot open output file: " + o.output); out = &file; }
    *out << "operation,n,k,lost,chunk_bytes,compute_workers,compute_kernel,warmup,iterations,payload_bytes_per_operation,helper_bytes_per_operation,mean_us_per_operation,median_us_per_operation,p95_us_per_operation,p99_us_per_operation,min_us_per_operation,max_us_per_operation,operations_per_second,effective_payload_mib_per_second,measured_scope,decode_kernel_effective,sample_us\n";
    write_row(*out, "encode", o, encode, W::Structure::kK * o.chunk_bytes, 0U, "Encoder::encode_bulk_bytes_with_reader including output and intermediate allocation");
    write_row(*out, "decode", o, decode, o.chunk_bytes, helper_bytes, "Repairer::recover_bulk_bytes_with_reader including output allocation");
    std::cerr << "Completed bulk codec benchmark; checksum=" << benchmark_sink << '\n'; return 0;
}
}  // namespace
int main(int argc, char** argv) { try { return run(parse_options(argc, argv)); } catch (const std::exception& e) { std::cerr << "wise_code_codec_benchmark: " << e.what() << "\nUse --help for usage.\n"; return 2; } }
