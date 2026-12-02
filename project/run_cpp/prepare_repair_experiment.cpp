#include "client.h"
#include "config.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
struct Options {
  std::string config_path;
  int target_stripe_count = 0;
  bool has_target_stripe_count = false;
};

void print_usage(std::ostream &out) {
  out << "Usage: prepare_repair_experiment [--target-stripe-count N] "
         "[--config PATH] [--stripe-count N (alias)]"
      << std::endl;
}

bool parse_positive_int(const std::string &text, int &value) {
  if (text.empty())
    return false;
  errno = 0;
  char *end = nullptr;
  const long parsed = std::strtol(text.c_str(), &end, 10);
  if (errno == ERANGE || end == text.c_str() || *end != '\0' || parsed <= 0 ||
      parsed > INT_MAX)
    return false;
  value = static_cast<int>(parsed);
  return true;
}

bool parse_options(int argc, char **argv, Options &options,
                   std::string &error) {
  bool has_config = false;
  for (int i = 1; i < argc; ++i) {
    const std::string argument = argv[i];
    if (argument == "--target-stripe-count" || argument == "--stripe-count") {
      if (options.has_target_stripe_count) {
        error = "duplicate target stripe count option (use only one of "
                "--target-stripe-count and --stripe-count)";
        return false;
      }
      if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0) {
        error = "missing value for " + argument;
        return false;
      }
      ++i;
      if (!parse_positive_int(argv[i], options.target_stripe_count)) {
        error = "invalid " + argument + " '" + std::string(argv[i]) +
                "'; expected a positive integer within int range";
        return false;
      }
      options.has_target_stripe_count = true;
    } else if (argument == "--config") {
      if (has_config) {
        error = "duplicate option --config";
        return false;
      }
      if (i + 1 >= argc || std::string(argv[i + 1]).rfind("--", 0) == 0) {
        error = "missing value for --config";
        return false;
      }
      ++i;
      options.config_path = argv[i];
      if (options.config_path.empty()) {
        error = "empty value for --config";
        return false;
      }
      has_config = true;
    } else {
      error = "unknown argument '" + argument + "'";
      return false;
    }
  }
  return true;
}

std::string config_path_from_executable(const char *argv0) {
  char cwd[4096];
  if (getcwd(cwd, sizeof(cwd)) == nullptr)
    throw std::runtime_error("cannot determine current working directory");
  std::string executable(argv0);
  const size_t slash = executable.rfind('/');
  if (slash == std::string::npos)
    return std::string(cwd) + "/project/config/parameterConfiguration.xml";
  std::string directory = executable.substr(0, slash);
  if (directory.empty() || directory.front() != '/')
    directory = std::string(cwd) + "/" + directory;
  const std::string direct_build_path =
      directory + "/../config/parameterConfiguration.xml";
  if (access(direct_build_path.c_str(), R_OK) == 0)
    return direct_build_path;
  return directory + "/../../config/parameterConfiguration.xml";
}

bool validate_unique(const std::vector<int> &ids, const std::string &label) {
  const std::set<int> unique(ids.begin(), ids.end());
  if (unique.size() == ids.size())
    return true;
  std::cerr << "Error: " << label << " stripe list contains duplicate IDs."
            << std::endl;
  return false;
}

void print_ids(const std::vector<int> &ids) {
  for (size_t i = 0; i < ids.size(); ++i)
    std::cout << (i == 0 ? "" : ",") << ids[i];
  std::cout << std::endl;
}
} // namespace

int main(int argc, char **argv) {
  Options options;
  std::string argument_error;
  if (!parse_options(argc, argv, options, argument_error)) {
    std::cerr << "Error: " << argument_error << std::endl;
    print_usage(std::cerr);
    return 2;
  }
  try {
    const std::string config_path = options.config_path.empty()
                                        ? config_path_from_executable(argv[0])
                                        : options.config_path;
    const ECProject::Config *config =
        ECProject::Config::getInstance(config_path);
    const int target_count = options.has_target_stripe_count
                                 ? options.target_stripe_count
                                 : config->RepairStripeCount;
    std::cout << "Prepare configuration: code=" << config->CodeType
              << ", k=" << config->k << ", r=" << config->r
              << ", z=" << config->z << ", n=" << config->n
              << ", node_count=" << config->NodeNum
              << ", block_size=" << config->BlockSize
              << ", target_stripe_count=" << target_count << std::endl;

    const std::string client_ip = config->ClientIP;
    ECProject::Client client(client_ip, 44444,
                             config->CoordinatorIP + ":" +
                                 std::to_string(config->CoordinatorPort),
                             config_path, true);
    std::cout << client.sayHelloToCoordinatorByGrpc(
                     "Repair experiment preparation: " + client_ip + ":44444")
              << std::endl;

    std::vector<int> before;
    std::string list_error;
    if (!client.list_stripes(before, &list_error)) {
      std::cerr << "Error: cannot list stripes before preparation: "
                << list_error << std::endl;
      return 1;
    }
    if (!validate_unique(before, "before"))
      return 1;

    const size_t existing_count = before.size();
    std::cout << "Stripe preparation target: target=" << target_count
              << ", existing=" << existing_count;
    if (existing_count > static_cast<size_t>(target_count)) {
      std::cout << ", to_create=0" << std::endl;
      std::cerr << "Error: existing stripe count " << existing_count
                << " exceeds target " << target_count
                << "; no stripes created or deleted." << std::endl;
      return 1;
    }

    const size_t to_create = static_cast<size_t>(target_count) - existing_count;
    std::cout << ", to_create=" << to_create << std::endl;
    if (to_create == 0) {
      std::cout << "Already at target stripe total; no set calls are needed."
                << std::endl;
      std::cout << "Stripe counts: before=" << existing_count
                << ", after=" << existing_count << ", new=0" << std::endl;
      std::cout << "Preparation succeeded: completed=0, total=" << target_count
                << std::endl;
      return 0;
    }

    const auto start = std::chrono::steady_clock::now();
    size_t completed = 0;
    for (; completed < to_create; ++completed) {
      if (!client.set()) {
        std::cerr << "Error: stripe creation failed; target=" << target_count
                  << ", existing=" << existing_count
                  << ", to_create=" << to_create << ", completed=" << completed
                  << std::endl;
        return 1;
      }
    }
    const auto finish = std::chrono::steady_clock::now();

    std::vector<int> after;
    if (!client.list_stripes(after, &list_error)) {
      std::cerr << "Error: cannot list stripes after preparation: "
                << list_error << std::endl;
      return 1;
    }
    if (!validate_unique(after, "after"))
      return 1;

    const std::set<int> before_set(before.begin(), before.end());
    const std::set<int> after_set(after.begin(), after.end());
    std::vector<int> created;
    std::set_difference(after_set.begin(), after_set.end(), before_set.begin(),
                        before_set.end(), std::back_inserter(created));
    std::cout << "Stripe counts: before=" << existing_count
              << ", after=" << after.size() << ", new=" << created.size()
              << std::endl;
    for (int id : before_set) {
      if (after_set.count(id) == 0) {
        std::cerr << "Error: pre-existing stripe " << id
                  << " disappeared during preparation; target=" << target_count
                  << ", existing=" << existing_count
                  << ", created=" << created.size() << "." << std::endl;
        return 1;
      }
    }
    if (after.size() != static_cast<size_t>(target_count)) {
      std::cerr << "Error: after stripe count " << after.size()
                << " does not equal target " << target_count
                << "; existing=" << existing_count
                << ", created=" << created.size() << "." << std::endl;
      return 1;
    }
    if (created.size() != to_create) {
      std::cerr << "Error: created stripe count " << created.size()
                << " does not equal required " << to_create
                << "; target=" << target_count
                << ", existing=" << existing_count << "." << std::endl;
      return 1;
    }
    std::cout << "New stripe IDs: first=" << created.front()
              << ", last=" << created.back() << std::endl;
    std::cout << "New stripe ID list: ";
    print_ids(created);

    const double seconds =
        std::chrono::duration<double>(finish - start).count();
    const double stripes_per_second =
        seconds > 0.0 ? static_cast<double>(to_create) / seconds : 0.0;
    const double logical_mib_per_second =
        seconds > 0.0 ? static_cast<double>(to_create) * config->k *
                            config->BlockSize / (1024.0 * 1024.0) / seconds
                      : 0.0;
    std::cout << std::fixed << std::setprecision(6)
              << "Preparation succeeded: completed=" << completed
              << ", total=" << target_count << ", total_seconds=" << seconds
              << ", stripes_per_second=" << stripes_per_second
              << ", logical_data_MiB_per_second=" << logical_mib_per_second
              << std::endl;
    return 0;
  } catch (const std::exception &error) {
    std::cerr << "Error: " << error.what() << std::endl;
    return 1;
  }
}
