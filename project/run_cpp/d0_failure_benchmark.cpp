#include "client.h"
#include "config.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace {

struct Options {
  int repeat = 10;
  int warmup = 2;
  int stripe_id = -1;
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

int parse_integer(const std::string &flag, const std::string &value,
                  bool allow_minus_one, bool allow_zero) {
  size_t pos = 0;
  long long parsed = 0;
  try {
    parsed = std::stoll(value, &pos);
  } catch (...) {
    throw std::invalid_argument("invalid value for " + flag);
  }
  const long long minimum = allow_minus_one ? -1 : (allow_zero ? 0 : 1);
  if (pos != value.size() || parsed < minimum || parsed > 1000000)
    throw std::invalid_argument("value out of range for " + flag);
  return static_cast<int>(parsed);
}

Options parse_options(int argc, char **argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    if (flag != "--repeat" && flag != "--warmup" && flag != "--stripe" &&
        flag != "--config")
      throw std::invalid_argument("unknown option " + flag);
    if (++i == argc)
      throw std::invalid_argument("missing value for " + flag);
    const std::string value = argv[i];
    if (flag == "--repeat")
      options.repeat = parse_integer(flag, value, false, false);
    else if (flag == "--warmup")
      options.warmup = parse_integer(flag, value, false, true);
    else if (flag == "--stripe")
      options.stripe_id = parse_integer(flag, value, true, true);
    else if (value.empty())
      throw std::invalid_argument("missing value for " + flag);
    else
      options.config_path = value;
  }
  return options;
}

void print_summary(const std::string &name, std::vector<double> samples,
                   int expected) {
  std::sort(samples.begin(), samples.end());
  std::cout << "Summary " << name << ": success=" << samples.size() << "/"
            << expected;
  if (!samples.empty()) {
    double total = 0.0;
    for (double value : samples)
      total += value;
    const size_t count = samples.size();
    const double median =
        (samples[(count - 1) / 2] + samples[count / 2]) / 2.0;
    const size_t p95 = static_cast<size_t>(std::ceil(count * 0.95)) - 1;
    std::cout << " min=" << samples.front() << " mean=" << total / count
              << " median=" << median << " p95=" << samples[p95]
              << " max=" << samples.back() << " s";
  }
  std::cout << std::endl;
}

} // namespace

int main(int argc, char **argv) {
  Options options;
  try {
    options = parse_options(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << "Error: " << error.what() << '\n'
              << "Usage: " << argv[0]
              << " [--stripe ID] [--repeat N] [--warmup N]"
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
  if (config->k < 1 || config->BlockSize < 1) {
    std::cerr << "Error: invalid k or block size." << std::endl;
    return 1;
  }

  const int client_port = 44445;
  ECProject::Client client(config->ClientIP, client_port,
                           config->CoordinatorIP + ":" +
                               std::to_string(config->CoordinatorPort),
                           config_path, options.stripe_id < 0);
  std::cout << client.sayHelloToCoordinatorByGrpc(
                   "D0 failure benchmark: " + config->ClientIP + ":" +
                   std::to_string(client_port))
            << std::endl;

  int stripe_id = options.stripe_id;
  const std::vector<int> previous = client.list_stripes();
  if (stripe_id >= 0) {
    if (std::find(previous.begin(), previous.end(), stripe_id) ==
        previous.end()) {
      std::cerr << "Error: requested stripe " << stripe_id
                << " does not exist." << std::endl;
      return 1;
    }
  } else {
    if (!client.set()) {
      std::cerr << "Error: failed to create benchmark stripe." << std::endl;
      return 1;
    }
    std::vector<int> created;
    for (int id : client.list_stripes())
      if (std::find(previous.begin(), previous.end(), id) == previous.end())
        created.push_back(id);
    if (created.size() != 1) {
      std::cerr << "Error: cannot uniquely identify the new stripe; stop "
                   "concurrent stripe creation."
                << std::endl;
      return 1;
    }
    stripe_id = created.front();
  }

  const int d0_global_id = stripe_id * config->k;
  const size_t block_size = config->BlockSize;
  const double block_mib =
      static_cast<double>(block_size) / (1024.0 * 1024.0);
  std::cout << "D0 failure benchmark: stripe=" << stripe_id
            << ", failed_block=D0(0), global_block=" << d0_global_id
            << ", block_size=" << block_size << ", repeat=" << options.repeat
            << ", warmup=" << options.warmup << std::endl;

  std::vector<double> normal_samples;
  std::vector<double> degraded_samples;
  std::vector<double> repair_samples;
  for (int iteration = 0; iteration < options.warmup + options.repeat;
       ++iteration) {
    const bool warming_up = iteration < options.warmup;
    const int round =
        warming_up ? iteration + 1 : iteration - options.warmup + 1;
    const char *kind = warming_up ? "Warmup" : "Measured";

    const auto normal_start = std::chrono::steady_clock::now();
    const auto normal = client.get_blocks(d0_global_id, d0_global_id);
    const auto normal_end = std::chrono::steady_clock::now();
    if (!normal) {
      std::cerr << "Error: normal D0 read failed in round " << round
                << std::endl;
      return 1;
    }

    const auto degraded_start = std::chrono::steady_clock::now();
    const auto degraded = client.get_degraded_read_block(stripe_id, 0);
    const auto degraded_end = std::chrono::steady_clock::now();
    if (!degraded ||
        std::memcmp(normal.get(), degraded.get(), block_size) != 0) {
      std::cerr << "Error: degraded D0 read failed or data differs in round "
                << round << std::endl;
      return 1;
    }

    double repair_time = 0.0;
    const auto repair_wall_start = std::chrono::steady_clock::now();
    const bool repaired = client.repair_boost_block(stripe_id, 0, repair_time);
    const auto repair_wall_end = std::chrono::steady_clock::now();
    if (!repaired) {
      std::cerr << "Error: D0 repair/write-back failed in round " << round
                << std::endl;
      return 1;
    }

    const auto verify = client.get_blocks(d0_global_id, d0_global_id);
    if (!verify || std::memcmp(normal.get(), verify.get(), block_size) != 0) {
      std::cerr << "Error: D0 data differs after repair in round " << round
                << std::endl;
      return 1;
    }

    const double normal_time =
        std::chrono::duration<double>(normal_end - normal_start).count();
    const double degraded_time =
        std::chrono::duration<double>(degraded_end - degraded_start).count();
    const double repair_wall =
        std::chrono::duration<double>(repair_wall_end - repair_wall_start)
            .count();
    std::cout << kind << " round=" << round
              << " case=D0-normal latency=" << normal_time
              << " s MiB/s=" << block_mib / normal_time << std::endl;
    std::cout << kind << " round=" << round
              << " case=D0-degraded-read latency=" << degraded_time
              << " s MiB/s=" << block_mib / degraded_time
              << " data_match=true" << std::endl;
    std::cout << kind << " round=" << round
              << " case=D0-repair-writeback latency=" << repair_time
              << " s wall=" << repair_wall
              << " s rpc_overhead=" << repair_wall - repair_time
              << " s data_match_after_repair=true" << std::endl;

    if (!warming_up) {
      normal_samples.push_back(normal_time);
      degraded_samples.push_back(degraded_time);
      repair_samples.push_back(repair_time);
    }
  }

  print_summary("D0 normal read", normal_samples, options.repeat);
  print_summary("D0 degraded read", degraded_samples, options.repeat);
  print_summary("D0 repair and write-back", repair_samples, options.repeat);
  std::cout << "D0 failure benchmark completed: result=SUCCESS" << std::endl;
  return 0;
}
