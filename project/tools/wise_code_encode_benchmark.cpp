#include "wise_code/reference_codec.h"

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
using Clock = std::chrono::steady_clock;

volatile std::uint64_t benchmark_sink = 0U;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    std::size_t lanes = 64U;
    std::size_t warmup = 20U;
    std::size_t iterations = 100U;
    std::string output = "-";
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
    out << "Usage: wise_code_encode_benchmark [options]\n"
        << "  --artifact PATH       Coefficient artifact (default: official artifact)\n"
        << "  --lanes N             Independent stripes per batch (default: 64)\n"
        << "  --warmup N            Unmeasured batches (default: 20)\n"
        << "  --iterations N        Measured batches (default: 100)\n"
        << "  --output PATH|-       CSV destination (default: stdout)\n"
        << "  --help                Show this help\n";
}

std::size_t parse_size(const std::string& text, const std::string& option, bool allow_zero) {
    if (text.empty() || text.front() == '-') {
        throw std::invalid_argument(option + " requires a non-negative integer");
    }
    std::size_t used = 0U;
    unsigned long long value = 0U;
    try {
        value = std::stoull(text, &used);
    } catch (const std::exception&) {
        throw std::invalid_argument(option + " requires a non-negative integer");
    }
    if (used != text.size() || value > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument(option + " requires a valid integer");
    }
    if (!allow_zero && value == 0U) {
        throw std::invalid_argument(option + " must be greater than zero");
    }
    return static_cast<std::size_t>(value);
}

Options parse_options(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") {
            print_help(std::cout);
            std::exit(0);
        }
        if (argument.rfind("--", 0U) != 0U) {
            throw std::invalid_argument("unexpected positional argument: " + argument);
        }
        if (i + 1 >= argc) throw std::invalid_argument("missing value for " + argument);
        const std::string value = argv[++i];
        if (argument == "--artifact") options.artifact = value;
        else if (argument == "--lanes") options.lanes = parse_size(value, argument, false);
        else if (argument == "--warmup") options.warmup = parse_size(value, argument, true);
        else if (argument == "--iterations") options.iterations = parse_size(value, argument, false);
        else if (argument == "--output") options.output = value;
        else throw std::invalid_argument("unknown option: " + argument);
    }
    if (options.artifact.empty()) throw std::invalid_argument("--artifact must not be empty");
    if (options.output.empty()) throw std::invalid_argument("--output must not be empty");
    return options;
}

C::DataChunks make_data(std::size_t lane) {
    C::DataChunks data{};
    for (std::size_t chunk = 0; chunk < data.size(); ++chunk) {
        for (std::size_t subchunk = 0; subchunk < data[chunk].size(); ++subchunk) {
            data[chunk][subchunk] = static_cast<W::GF16::Element>(
                (lane * 104729U + chunk * 811U + subchunk * 4051U + 0x2345U) & 0xFFFFU);
        }
    }
    return data;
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

int run(const Options& options) {
    const auto setup_begin = Clock::now();
    C::Encoder encoder(options.artifact);
    const auto setup_end = Clock::now();
    const double setup_seconds = std::chrono::duration<double>(setup_end - setup_begin).count();

    std::vector<C::DataChunks> inputs;
    inputs.reserve(options.lanes);
    for (std::size_t lane = 0; lane < options.lanes; ++lane) inputs.push_back(make_data(lane));

    std::vector<C::ParityChunks> outputs(options.lanes);
    for (std::size_t lane = 0; lane < options.lanes; ++lane) {
        outputs[lane] = encoder.encode(inputs[lane]);
        if (!encoder.verify_codeword(inputs[lane], outputs[lane])) {
            throw std::runtime_error("preflight encoded codeword verification failed");
        }
    }

    std::vector<double> per_stripe_us;
    per_stripe_us.reserve(options.iterations);
    double total_seconds = 0.0;
    const std::size_t batches = options.warmup + options.iterations;
    for (std::size_t batch = 0; batch < batches; ++batch) {
        const auto begin = Clock::now();
        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            outputs[lane] = encoder.encode(inputs[lane]);
        }
        const auto end = Clock::now();

        for (std::size_t lane = 0; lane < options.lanes; ++lane) {
            benchmark_sink ^= outputs[lane][batch % outputs[lane].size()]
                                            [batch % W::Structure::kAlpha];
        }
        if (batch >= options.warmup) {
            const double seconds = std::chrono::duration<double>(end - begin).count();
            total_seconds += seconds;
            per_stripe_us.push_back(seconds * 1.0e6 / options.lanes);
        }
    }

    const auto stats = statistics(per_stripe_us);
    constexpr std::size_t input_bytes = W::Structure::kK * W::Structure::kAlpha *
                                        W::GF16::kSerializedElementSize;
    constexpr std::size_t parity_bytes = (W::Structure::kN - W::Structure::kK) *
                                         W::Structure::kAlpha * W::GF16::kSerializedElementSize;
    const std::size_t measured_stripes = options.lanes * options.iterations;
    const double stripes_per_second = static_cast<double>(measured_stripes) / total_seconds;
    const double input_mib_per_second = static_cast<double>(input_bytes) * stripes_per_second /
                                        (1024.0 * 1024.0);
    const double parity_mib_per_second = static_cast<double>(parity_bytes) * stripes_per_second /
                                         (1024.0 * 1024.0);

    std::ofstream file;
    std::ostream* output = &std::cout;
    if (options.output != "-") {
        file.open(options.output, std::ios::out | std::ios::trunc);
        if (!file) throw std::runtime_error("cannot open output file: " + options.output);
        output = &file;
    }
    *output << "method,lanes,warmup,iterations,measured_stripes,input_bytes_per_stripe,"
               "parity_bytes_per_stripe,encoder_setup_seconds,mean_us_per_stripe,"
               "median_us_per_stripe,p95_us_per_stripe,p99_us_per_stripe,min_us_per_stripe,"
               "max_us_per_stripe,stripes_per_second,useful_input_mib_per_second,"
               "parity_output_mib_per_second,measured_scope\n";
    *output << "reference_encode," << options.lanes << ',' << options.warmup << ','
            << options.iterations << ',' << measured_stripes << ',' << input_bytes << ','
            << parity_bytes << ',' << std::fixed << std::setprecision(9) << setup_seconds << ','
            << std::setprecision(6) << stats.mean << ',' << stats.median << ',' << stats.p95 << ','
            << stats.p99 << ',' << stats.minimum << ',' << stats.maximum << ','
            << stripes_per_second << ',' << input_mib_per_second << ','
            << parity_mib_per_second << ','
            << "Encoder::encode only; excludes artifact load, inverse construction, input preparation, and correctness verification\n";
    std::cerr << "Completed " << measured_stripes << " measured stripe(s); checksum="
              << benchmark_sink << '\n';
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    try {
        return run(parse_options(argc, argv));
    } catch (const std::exception& error) {
        std::cerr << "wise_code_encode_benchmark: " << error.what()
                  << "\nUse --help for usage.\n";
        return 2;
    }
}
