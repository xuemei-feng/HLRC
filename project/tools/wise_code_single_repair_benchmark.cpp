#include "wise_code/reference_codec.h"
#include "wise_code/reference_decoder.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace C = W::ReferenceCodec;
namespace D = W::ReferenceDecoder;
namespace S = W::SingleRepair;
using Clock = std::chrono::steady_clock;

volatile std::uint64_t benchmark_sink = 0U;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    std::size_t lanes = 64U;
    std::size_t warmup = 2U;
    std::size_t iterations = 10U;
    bool all_lost = true;
    std::size_t lost = 0U;
    std::string output = "-";
    bool compare_decoder = false;
};

struct Statistics {
    double mean;
    double median;
    double p95;
    double p99;
    double minimum;
    double maximum;
};

void print_help(std::ostream& out) {
    out << "Usage: wise_code_single_repair_benchmark [options]\n"
        << "  --artifact PATH              Coefficient artifact (default: official artifact)\n"
        << "  --lanes N                    Independent codewords per batch (default: 64)\n"
        << "  --warmup N                   Unmeasured batches (default: 2)\n"
        << "  --iterations N               Measured batches (default: 10)\n"
        << "  --lost all|INDEX             Lost chunk(s), INDEX is 0..99 (default: all)\n"
        << "  --output PATH|-              CSV destination (default: stdout)\n"
        << "  --compare-decoder BOOL       Include dense reference decoder (default: false)\n"
        << "  --no-decoder                 Disable reference decoder comparison\n"
        << "  --help                       Show this help\n";
}

std::size_t parse_size(const std::string& text, const std::string& option, bool allow_zero) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option + " requires a non-negative integer");
    std::size_t used = 0U;
    unsigned long long value = 0U;
    try { value = std::stoull(text, &used); }
    catch (const std::exception&) { throw std::invalid_argument(option + " requires a non-negative integer"); }
    if (used != text.size() || value > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument(option + " requires a valid integer");
    }
    if (!allow_zero && value == 0U) throw std::invalid_argument(option + " must be greater than zero");
    return static_cast<std::size_t>(value);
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
        if (argument == "--help") { print_help(std::cout); std::exit(0); }
        if (argument == "--no-decoder") { options.compare_decoder = false; continue; }
        if (argument.rfind("--", 0U) != 0U) throw std::invalid_argument("unexpected positional argument: " + argument);
        if (i + 1 >= argc) throw std::invalid_argument("missing value for " + argument);
        const std::string value = argv[++i];
        if (argument == "--artifact") options.artifact = value;
        else if (argument == "--lanes") options.lanes = parse_size(value, argument, false);
        else if (argument == "--warmup") options.warmup = parse_size(value, argument, true);
        else if (argument == "--iterations") options.iterations = parse_size(value, argument, false);
        else if (argument == "--output") options.output = value;
        else if (argument == "--compare-decoder") options.compare_decoder = parse_bool(value, argument);
        else if (argument == "--lost") {
            if (value == "all") options.all_lost = true;
            else {
                options.all_lost = false;
                options.lost = parse_size(value, argument, true);
                if (options.lost >= W::Structure::kN) throw std::invalid_argument("--lost INDEX must be in 0..99");
            }
        } else throw std::invalid_argument("unknown option: " + argument);
    }
    if (options.artifact.empty()) throw std::invalid_argument("--artifact must not be empty");
    if (options.output.empty()) throw std::invalid_argument("--output must not be empty");
    return options;
}

C::CodewordChunks make_codeword(C::Encoder& encoder, std::size_t lane) {
    C::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk) {
            data[chunk][subchunk] = static_cast<W::GF16::Element>(
                (lane * 104729U + chunk * 811U + subchunk * 4051U + 0x2345U) & 0xFFFFU);
        }
    }
    const auto parity = encoder.encode(data);
    C::CodewordChunks codeword{};
    std::copy(data.begin(), data.end(), codeword.begin());
    std::copy(parity.begin(), parity.end(), codeword.begin() + W::Structure::kK);
    return codeword;
}

D::PartialCodeword make_partial(const C::CodewordChunks& codeword, std::size_t lost) {
    D::PartialCodeword partial{};
    for (std::size_t chunk = 0; chunk < partial.size(); ++chunk) partial[chunk] = codeword[chunk];
    partial[lost].reset();
    return partial;
}

Statistics statistics(std::vector<double> samples) {
    std::sort(samples.begin(), samples.end());
    const auto nearest_rank = [&](double probability) {
        const auto rank = static_cast<std::size_t>(std::ceil(probability * samples.size()));
        return samples[std::max<std::size_t>(1U, rank) - 1U];
    };
    return {std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size(),
            nearest_rank(0.50), nearest_rank(0.95), nearest_rank(0.99),
            samples.front(), samples.back()};
}

std::string csv_escape(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string escaped = "\"";
    for (const char character : value) escaped += character == '\"' ? "\"\"" : std::string(1U, character);
    return escaped + "\"";
}

void audit_reader(const S::Repairer& repairer, const C::CodewordChunks& codeword,
                  std::size_t lost, const S::RepairPlan& plan) {
    std::set<std::pair<std::size_t, std::size_t>> planned;
    for (const auto& helper : plan.helpers) {
        for (const auto subchunk : helper.subchunks) planned.emplace(helper.chunk, subchunk);
    }
    std::set<std::pair<std::size_t, std::size_t>> seen;
    std::size_t calls = 0U;
    const auto recovered = repairer.recover_with_reader(lost, [&](std::size_t chunk, std::size_t subchunk) {
        ++calls;
        if (chunk == lost || planned.count({chunk, subchunk}) != 1U ||
            !seen.emplace(chunk, subchunk).second) {
            throw std::runtime_error("reader audit observed an invalid request");
        }
        return codeword[chunk][subchunk];
    });
    if (calls != plan.total_elements || seen != planned || recovered != codeword[lost]) {
        throw std::runtime_error("reader audit or repair correctness failed");
    }
}

struct Timings {
    std::vector<double> per_lane_us;
    double total_seconds = 0.0;
};

Timings benchmark_repair(const Options& options, const S::Repairer& repairer,
                         const std::vector<C::CodewordChunks>& codewords,
                         std::size_t lost, const S::RepairPlan& plan) {
    Timings timings;
    timings.per_lane_us.reserve(options.iterations);
    const std::size_t total_batches = options.warmup + options.iterations;
    for (std::size_t batch = 0; batch < total_batches; ++batch) {
        std::vector<C::Chunk> recovered(options.lanes);
        std::size_t calls = 0U;
        const auto begin = Clock::now();
        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            recovered[lane] = repairer.recover_with_reader(
                lost, [&](std::size_t chunk, std::size_t subchunk) {
                    ++calls;
                    return codewords[lane][chunk][subchunk];
                });
        }
        const auto end = Clock::now();
        if (calls != options.lanes * plan.total_elements) {
            throw std::runtime_error("timed reader call count does not match repair plan");
        }
        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            if (recovered[lane] != codewords[lane][lost]) throw std::runtime_error("timed repair mismatch");
            benchmark_sink ^= recovered[lane][batch % W::Structure::kAlpha];
        }
        if (batch >= options.warmup) {
            const double seconds = std::chrono::duration<double>(end - begin).count();
            timings.total_seconds += seconds;
            timings.per_lane_us.push_back(seconds * 1.0e6 / options.lanes);
        }
    }
    return timings;
}

Timings benchmark_decoder(const Options& options, const D::Decoder& decoder,
                          const std::vector<C::CodewordChunks>& codewords,
                          const std::vector<D::PartialCodeword>& partials, std::size_t lost) {
    Timings timings;
    timings.per_lane_us.reserve(options.iterations);
    const std::size_t total_batches = options.warmup + options.iterations;
    for (std::size_t batch = 0; batch < total_batches; ++batch) {
        std::vector<C::Chunk> recovered(options.lanes);
        const auto begin = Clock::now();
        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            recovered[lane] = decoder.decode(partials[lane], {lost}).front();
        }
        const auto end = Clock::now();
        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            if (recovered[lane] != codewords[lane][lost]) throw std::runtime_error("timed decoder mismatch");
            benchmark_sink ^= recovered[lane][batch % W::Structure::kAlpha];
        }
        if (batch >= options.warmup) {
            const double seconds = std::chrono::duration<double>(end - begin).count();
            timings.total_seconds += seconds;
            timings.per_lane_us.push_back(seconds * 1.0e6 / options.lanes);
        }
    }
    return timings;
}

void write_row(std::ostream& out, const std::string& method, std::size_t lost,
               const S::RepairPlan& plan, const Options& options,
               std::size_t siblings, std::size_t nonsiblings,
               std::size_t payload_elements, double normalized_chunks,
               const Timings& timings, const std::string& scope) {
    const auto stats = statistics(timings.per_lane_us);
    const double repairs_per_second = static_cast<double>(options.lanes * options.iterations) /
                                      timings.total_seconds;
    const double throughput = static_cast<double>(payload_elements * W::GF16::kSerializedElementSize *
                                                   options.lanes * options.iterations) /
                              timings.total_seconds / (1024.0 * 1024.0);
    out << method << ',' << lost << ',' << lost % W::Structure::kNMsr << ','
        << plan.s << ',' << plan.x << ',' << options.lanes << ',' << options.warmup << ','
        << options.iterations << ',' << siblings << ',' << nonsiblings << ','
        << payload_elements << ',' << payload_elements * W::GF16::kSerializedElementSize << ','
        << std::fixed << std::setprecision(6) << normalized_chunks << ','
        << stats.mean << ',' << stats.median << ',' << stats.p95 << ',' << stats.p99 << ','
        << stats.minimum << ',' << stats.maximum << ',' << repairs_per_second << ','
        << throughput << ',' << csv_escape(scope) << '\n';
}

int run(const Options& options) {
    std::cerr << "Preparing " << options.lanes << " independent codewords outside timed regions\n";
    C::Encoder encoder(options.artifact);
    S::Repairer repairer(options.artifact);
    std::unique_ptr<D::Decoder> decoder;
    if (options.compare_decoder) decoder = std::make_unique<D::Decoder>(options.artifact);
    std::vector<C::CodewordChunks> codewords;
    codewords.reserve(options.lanes);
    for (std::size_t lane = 0; lane < options.lanes; ++lane) codewords.push_back(make_codeword(encoder, lane));

    std::ofstream file;
    std::ostream* output = &std::cout;
    if (options.output != "-") {
        file.open(options.output, std::ios::out | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot open output file: " + options.output);
        output = &file;
    }
    *output << "method,lost_chunk,residue,s,x,lanes,warmup,iterations,sibling_helpers,"
               "nonsibling_helpers,payload_elements_per_lane,payload_bytes_per_lane,normalized_chunks,"
               "mean_us_per_lane,median_us_per_lane,p95_us_per_lane,p99_us_per_lane,min_us_per_lane,"
               "max_us_per_lane,repairs_per_second,effective_payload_mib_per_second,measured_scope\n";

    std::vector<std::size_t> losses;
    if (options.all_lost) {
        for (std::size_t lost = 0; lost < W::Structure::kN; ++lost) losses.push_back(lost);
    } else losses.push_back(options.lost);

    for (const auto lost : losses) {
        const auto plan = repairer.plan(lost);
        std::size_t siblings = 0U;
        for (const auto& helper : plan.helpers) {
            if (helper.chunk % W::Structure::kNMsr == lost % W::Structure::kNMsr) ++siblings;
        }
        audit_reader(repairer, codewords.front(), lost, plan);
        std::vector<D::PartialCodeword> partials;
        partials.reserve(options.lanes);
        for (const auto& codeword : codewords) partials.push_back(make_partial(codeword, lost));

        const auto repair_timings = benchmark_repair(options, repairer, codewords, lost, plan);
        write_row(*output, "single_low_traffic", lost, plan, options, siblings,
                  plan.helpers.size() - siblings, plan.total_elements,
                  plan.normalized_chunk_traffic, repair_timings,
                  "provider callback+map gather+matrix and RHS construction+solve+recovered chunk construction; excludes artifact load+plan+encoding+partial preparation+correctness comparison");
        if (decoder) {
            const auto decoder_timings = benchmark_decoder(options, *decoder, codewords, partials, lost);
            constexpr std::size_t decoder_elements = (W::Structure::kN - 1U) * W::Structure::kAlpha;
            write_row(*output, "reference_decoder", lost, plan, options, 0U,
                      W::Structure::kN - 1U, decoder_elements,
                      static_cast<double>(decoder_elements) / W::Structure::kAlpha,
                      decoder_timings,
                      "dense decoder matrix and RHS construction+solve+recovered chunk construction over logical healthy input scope; excludes artifact load+encoding+partial preparation+correctness comparison");
        }
    }
    std::cerr << "Completed " << losses.size() << " lost position(s); checksum=" << benchmark_sink << '\n';
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try { return run(parse_options(argc, argv)); }
    catch (const std::exception& error) {
        std::cerr << "wise_code_single_repair_benchmark: " << error.what() << "\nUse --help for usage.\n";
        return 2;
    }
}
