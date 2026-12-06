#include "client.h"
#include "config.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

struct Options {
  int repeat = 10;
  int warmup = 2;
  std::string mode = "all";
  std::string config_path;
};

std::string config_path_from_executable(const char *executable) {
  char cwd[4096];
  if (getcwd(cwd, sizeof(cwd)) == nullptr)
    throw std::runtime_error("cannot determine current working directory");
  std::string path(executable);
  const size_t slash = path.rfind('/');
  std::string directory = slash == std::string::npos ? std::string(cwd)
                                                      : path.substr(0, slash);
  if (directory.empty() || directory.front() != '/')
    directory = std::string(cwd) + "/" + directory;
  return directory + "/../../config/parameterConfiguration.xml";
}

int parse_nonnegative(const std::string &flag, const std::string &value,
                      bool positive) {
  if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument("invalid value for " + flag);
  const long long parsed = std::stoll(value);
  if ((positive && parsed < 1) || (!positive && parsed < 0) || parsed > 1000000)
    throw std::invalid_argument("value out of range for " + flag);
  return static_cast<int>(parsed);
}

Options parse_options(int argc, char **argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    if (flag != "--repeat" && flag != "--warmup" && flag != "--mode" &&
        flag != "--config")
      throw std::invalid_argument("unknown option " + flag);
    if (++i == argc)
      throw std::invalid_argument("missing value for " + flag);
    const std::string value = argv[i];
    if (flag == "--repeat")
      options.repeat = parse_nonnegative(flag, value, true);
    else if (flag == "--warmup")
      options.warmup = parse_nonnegative(flag, value, false);
    else if (flag == "--mode") {
      if (value != "block" && value != "stripe" && value != "all")
        throw std::invalid_argument(
            "--mode must be block, stripe, or all");
      options.mode = value;
    } else if (value.empty()) {
      throw std::invalid_argument("missing value for " + flag);
    } else {
      options.config_path = value;
    }
  }
  return options;
}

void print_summary(const std::string &name, std::vector<double> samples,
                   int expected, size_t block_size) {
  std::sort(samples.begin(), samples.end());
  if (samples.empty()) {
    std::cout << "Summary " << name << ": success=0/" << expected << std::endl;
    return;
  }
  double total = 0.0;
  for (double value : samples)
    total += value;
  const size_t count = samples.size();
  const double mean = total / count;
  const double median =
      (samples[(count - 1) / 2] + samples[count / 2]) / 2.0;
  const size_t p95_index = static_cast<size_t>(std::ceil(count * 0.95)) - 1;
  const double mib = static_cast<double>(block_size) / (1024.0 * 1024.0);
  std::cout << "Summary " << name << ": success=" << count << "/" << expected
            << " min=" << samples.front() << " mean=" << mean
            << " median=" << median << " p95=" << samples[p95_index]
            << " max=" << samples.back() << " s mean_MiB/s=" << mib / mean
            << std::endl;
}

} // namespace

int main(int argc, char **argv) {
  Options options;
  try {
    options = parse_options(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << "Error: " << error.what() << '\n'
              << "Usage: " << argv[0]
              << " [--mode block|stripe|all] [--repeat N] [--warmup N]"
                 " [--config config.xml]"
              << std::endl;
    return 2;
  }

  const std::string config_path = options.config_path.empty()
                                      ? config_path_from_executable(argv[0])
                                      : options.config_path;
  const ECProject::Config *config = nullptr;
  try {
    config = ECProject::Config::getInstance(config_path);
  } catch (const std::exception &error) {
    std::cerr << "Error: failed to load config: " << error.what() << std::endl;
    return 1;
  }
  if (config->n != config->NodeNum) {
    std::cerr << "Error: node-prefix read benchmark requires n == NodeNum; n="
              << config->n << ", NodeNum=" << config->NodeNum << std::endl;
    return 1;
  }
  const bool run_block = options.mode == "block" || options.mode == "all";
  const bool run_stripe = options.mode == "stripe" || options.mode == "all";
  if (config->k < 1 || config->NodeNum < 1 ||
      (run_stripe && (config->k < 4 || config->NodeNum < 4))) {
    std::cerr << "Error: block mode requires at least one data block/node; "
                 "stripe mode requires at least four data blocks/nodes."
              << std::endl;
    return 1;
  }

  const int client_port = 44444;
  ECProject::Client client(config->ClientIP, client_port,
                           config->CoordinatorIP + ":" +
                               std::to_string(config->CoordinatorPort),
                           config_path);
  std::cout << client.sayHelloToCoordinatorByGrpc(
                   "Read benchmark: " + config->ClientIP + ":" +
                   std::to_string(client_port))
            << std::endl;

  const std::vector<int> previous_stripes = client.list_stripes();
  if (!client.set()) {
    std::cerr << "Error: failed to write the benchmark stripe." << std::endl;
    return 1;
  }
  std::vector<int> created_stripes;
  for (int id : client.list_stripes())
    if (std::find(previous_stripes.begin(), previous_stripes.end(), id) ==
        previous_stripes.end())
      created_stripes.push_back(id);
  if (created_stripes.size() != 1) {
    std::cerr << "Error: cannot uniquely identify the newly written stripe; "
                 "stop concurrent stripe creation."
              << std::endl;
    return 1;
  }

  const int stripe_id = created_stripes.front();
  if (stripe_id != 0) {
    std::cerr << "Error: node_0..node_3 must map to data blocks 0..3, which "
                 "requires the single benchmark stripe to have stripe ID 0; "
                 "the newly written stripe has ID "
              << stripe_id
              << ". Restart the coordinator with empty metadata and rerun."
              << std::endl;
    return 1;
  }

  const size_t block_size = config->BlockSize;
  const size_t stripe_size =
      static_cast<size_t>(config->k) * config->BlockSize;
  const double block_mib =
      static_cast<double>(block_size) / (1024.0 * 1024.0);
  const double stripe_mib =
      static_cast<double>(stripe_size) / (1024.0 * 1024.0);
  std::cout << "Benchmark target: mode=" << options.mode
            << ", stripe=0, block target=node_0/block_0"
            << ", stripe failure prefixes=[0], [0,1], [0,1,2], [0,1,2,3]"
            << ", repeat=" << options.repeat
            << ", warmup=" << options.warmup << std::endl;

  std::vector<double> block_normal_samples;
  std::vector<double> block_degraded_samples;
  const std::vector<std::string> stripe_case_names = {
      "normal", "degraded-1", "degraded-2", "degraded-3", "degraded-4"};
  std::vector<std::vector<double>> stripe_samples(stripe_case_names.size());

  for (int iteration = 0; iteration < options.warmup + options.repeat;
       ++iteration) {
    const bool warming_up = iteration < options.warmup;
    const int round =
        warming_up ? iteration + 1 : iteration - options.warmup + 1;
    const char *round_type = warming_up ? "Warmup" : "Measured";

    if (run_block) {
      const auto normal_start = std::chrono::steady_clock::now();
      const auto normal = client.get_blocks(0, 0);
      const auto normal_end = std::chrono::steady_clock::now();
      if (!normal) {
        std::cerr << "Error: single-block normal read failed in round "
                  << round << std::endl;
        return 1;
      }

      const auto degraded_start = std::chrono::steady_clock::now();
      const auto degraded = client.get_degraded_read_block(0, 0);
      const auto degraded_end = std::chrono::steady_clock::now();
      if (!degraded) {
        std::cerr << "Error: single-block degraded read failed in round "
                  << round << std::endl;
        return 1;
      }
      if (std::memcmp(normal.get(), degraded.get(), block_size) != 0) {
        std::cerr << "Error: single-block normal and degraded data differ in "
                     "round "
                  << round << std::endl;
        return 1;
      }

      const double normal_time =
          std::chrono::duration<double>(normal_end - normal_start).count();
      const double degraded_time =
          std::chrono::duration<double>(degraded_end - degraded_start).count();
      std::cout << round_type << " round=" << round
                << " scope=block case=normal latency=" << normal_time
                << " s MiB/s=" << block_mib / normal_time << std::endl;
      std::cout << round_type << " round=" << round
                << " scope=block case=degraded-1 failed_nodes=0 latency="
                << degraded_time << " s MiB/s=" << block_mib / degraded_time
                << " data_match=true" << std::endl;
      if (!warming_up) {
        block_normal_samples.push_back(normal_time);
        block_degraded_samples.push_back(degraded_time);
      }
    }

    if (run_stripe) {
      size_t normal_size = 0;
      const auto normal_start = std::chrono::steady_clock::now();
      const auto normal = client.get(std::to_string(stripe_id), normal_size);
      const auto normal_end = std::chrono::steady_clock::now();
      if (!normal || normal_size != stripe_size) {
        std::cerr << "Error: normal stripe read failed in round " << round
                  << std::endl;
        return 1;
      }
      const double normal_time =
          std::chrono::duration<double>(normal_end - normal_start).count();
      std::cout << round_type << " round=" << round
                << " scope=stripe case=normal latency=" << normal_time
                << " s MiB/s=" << stripe_mib / normal_time << std::endl;
      if (!warming_up)
        stripe_samples[0].push_back(normal_time);

      for (int failed_count = 1; failed_count <= 4; ++failed_count) {
        std::vector<int> failed_block_ids;
        for (int block_id = 0; block_id < failed_count; ++block_id)
          failed_block_ids.push_back(block_id);

        size_t degraded_size = 0;
        const auto degraded_start = std::chrono::steady_clock::now();
        const auto degraded = client.degraded_read_stripe(
            stripe_id, failed_block_ids, degraded_size);
        const auto degraded_end = std::chrono::steady_clock::now();
        if (!degraded || degraded_size != stripe_size) {
          std::cerr << "Error: " << failed_count
                    << "-block degraded stripe read failed in round " << round
                    << std::endl;
          return 1;
        }
        if (std::memcmp(normal.get(), degraded.get(), stripe_size) != 0) {
          std::cerr << "Error: " << failed_count
                    << "-block degraded data differs from normal data in round "
                    << round << std::endl;
          return 1;
        }

        const double degraded_time =
            std::chrono::duration<double>(degraded_end - degraded_start)
                .count();
        std::cout << round_type << " round=" << round
                  << " scope=stripe case=degraded-" << failed_count
                  << " failed_nodes=0.." << failed_count - 1
                  << " latency=" << degraded_time
                  << " s MiB/s=" << stripe_mib / degraded_time
                  << " data_match=true" << std::endl;
        if (!warming_up)
          stripe_samples[failed_count].push_back(degraded_time);
      }
    }
  }

  if (run_block) {
    print_summary("single-block normal read", block_normal_samples,
                  options.repeat, block_size);
    print_summary("single-block degraded read", block_degraded_samples,
                  options.repeat, block_size);
  }
  if (run_stripe)
    for (size_t i = 0; i < stripe_case_names.size(); ++i)
      print_summary(stripe_case_names[i] + " whole-stripe read",
                    stripe_samples[i], options.repeat, stripe_size);
  std::cout << "Read benchmark completed: result=SUCCESS" << std::endl;
  return 0;
}
