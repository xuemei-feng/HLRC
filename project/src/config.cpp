#include "config.h"
#include "tinyxml2.h"
#include "repair_transport_strategy.h"
#include "rp_transport.h"

#include <algorithm>
#include <cctype>
#include <limits>
#include <set>
#include <stdexcept>

namespace ECProject {
namespace {
const tinyxml2::XMLElement *requiredElement(const tinyxml2::XMLElement *root,
                                            const char *name,
                                            const std::string &path) {
  const auto *element = root->FirstChildElement(name);
  if (element == nullptr || element->GetText() == nullptr ||
      std::string(element->GetText()).empty())
    throw std::runtime_error("Missing required configuration field '" +
                             std::string(name) + "' in " + path);
  return element;
}

int requiredPositiveInt(const tinyxml2::XMLElement *root, const char *name,
                        const std::string &path) {
  const auto *element = requiredElement(root, name, path);
  int value = 0;
  if (element->QueryIntText(&value) != tinyxml2::XML_SUCCESS || value <= 0)
    throw std::runtime_error(
        "Invalid configuration field '" + std::string(name) +
        "': actual=" + element->GetText() + ", required=positive integer");
  return value;
}
} // namespace

Config *Config::instance = nullptr;

Config::Config(const std::string &configPath) {
  loadConfig(configPath);
  validateConfig();
  printConfigs();
}

void Config::validateConfig() const {
  static const std::set<std::string> supported = {
      "AzureLRC", "OptimalLRC", "UniformLRC", "LotusLRC", "UniLRC",
      "HLRC",     "NLRC",       "ALRC",       "OLRC"};
  if (supported.count(CodeType) == 0)
    throw std::runtime_error("Unsupported CodeType: actual=" + CodeType);
  if (AlignedSize <= 0 || UnitSize <= 0 || BlockSize == 0 ||
      CoordinatorPort <= 0 || CoordinatorPort > 65535 ||
      CoordinatorIP.empty() || AppendMode.empty())
    throw std::runtime_error(
        "Invalid non-positive or empty runtime configuration value");
  if (RepairConcurrency <= 0)
    throw std::runtime_error("Invalid RepairConcurrency: actual=" +
                             std::to_string(RepairConcurrency) +
                             ", required=positive integer");
  if (!RepairTransport.empty())
    (void)parse_repair_transport(RepairTransport, "XML RepairTransport");
  if (RepairPipelineSliceSize == 0 ||
      RepairPipelineSliceSize > kRpMaxSliceSize)
    throw std::runtime_error(
        "Invalid RepairPipelineSliceSize: actual=" +
        std::to_string(RepairPipelineSliceSize) + ", required=1.." +
        std::to_string(kRpMaxSliceSize));
  if (RepairStripeCount <= 0)
    throw std::runtime_error("Invalid RepairStripeCount: actual=" +
                             std::to_string(RepairStripeCount) +
                             ", required=positive integer");
  if (k <= 0 || r <= 0 || z <= 0)
    throw std::runtime_error(
        "Invalid coding parameters for " + CodeType +
        ": k=" + std::to_string(k) + ", r=" + std::to_string(r) +
        ", z=" + std::to_string(z) + ", required=positive values");
  if (CodeType == "UniLRC" && alpha <= 0)
    throw std::runtime_error(
        "Invalid alpha for UniLRC: actual=" + std::to_string(alpha) +
        ", required=positive integer");
  if (CodeType == "HLRC" && !((k == 64 && r == 2 && z == 6 && n == 72) ||
                              (k == 96 && r == 2 && z == 8 && n == 106) ||
                              (k == 128 && r == 2 && z == 10 && n == 140)))
    throw std::runtime_error(
        "Invalid HLRC parameters: k=" + std::to_string(k) +
        ", r=" + std::to_string(r) + ", z=" + std::to_string(z) +
        ", n=" + std::to_string(n) +
        ", required=(64,2,6,72), (96,2,8,106), or (128,2,10,140)");
  if (CodeType == "NLRC" && !((k == 64 && r == 3 && z == 5 && n == 72) ||
                              (k == 96 && r == 3 && z == 7 && n == 106) ||
                              (k == 128 && r == 3 && z == 9 && n == 140)))
    throw std::runtime_error(
        "Invalid NLRC parameters: k=" + std::to_string(k) +
        ", r=" + std::to_string(r) + ", z=" + std::to_string(z) +
        ", n=" + std::to_string(n) +
        ", required=(64,3,5,72), (96,3,7,106), or (128,3,9,140)");
  if (CodeType == "ALRC" && !((k == 64 && r == 3 && z == 5 && n == 72) ||
                              (k == 96 && r == 3 && z == 7 && n == 106) ||
                              (k == 128 && r == 3 && z == 9 && n == 140)))
    throw std::runtime_error(
        "Invalid ALRC parameters: k=" + std::to_string(k) +
        ", r=" + std::to_string(r) + ", z=" + std::to_string(z) +
        ", n=" + std::to_string(n) +
        ", required=(64,3,5,72), (96,3,7,106), or (128,3,9,140)");
  if (CodeType == "OLRC" && !((k == 64 && r == 3 && z == 5 && n == 72) ||
                              (k == 96 && r == 3 && z == 7 && n == 106) ||
                              (k == 128 && r == 3 && z == 9 && n == 140)))
    throw std::runtime_error(
        "Invalid OLRC parameters: k=" + std::to_string(k) +
        ", r=" + std::to_string(r) + ", z=" + std::to_string(z) +
        ", n=" + std::to_string(n) +
        ", required=(64,3,5,72), (96,3,7,106), or (128,3,9,140)");
  if (CodeType == "LotusLRC" && z % 2 != 0)
    throw std::runtime_error("Invalid LotusLRC z: actual=" + std::to_string(z) +
                             ", required=positive even value");
  if (CodeType == "LotusLRC" && k == 24 && (r != 1 || z != 4))
    throw std::runtime_error(
        "Invalid LotusLRC parameters for k=24: r=" + std::to_string(r) +
        ", z=" + std::to_string(z) + ", required=r=1,z=4");
  if (NodeNum < n)
    throw std::runtime_error("Insufficient NodeNum for code type " + CodeType +
                             ": actual=" + std::to_string(NodeNum) +
                             ", required=" + std::to_string(n));
}

Config *Config::getInstance(const std::string &configPath) {
  if (instance == nullptr)
    instance = new Config(configPath);
  return instance;
}

void Config::loadConfig(const std::string &configPath) {
  tinyxml2::XMLDocument doc;
  const auto status = doc.LoadFile(configPath.c_str());
  if (status != tinyxml2::XML_SUCCESS)
    throw std::runtime_error("Failed to load configuration file '" +
                             configPath + "': " + doc.ErrorStr());

  const tinyxml2::XMLElement *root = doc.RootElement();
  if (root == nullptr || std::string(root->Name()) != "Configuration")
    throw std::runtime_error("Invalid configuration root in " + configPath +
                             ": required=Configuration");

  AlignedSize = requiredPositiveInt(root, "AlignedSize", configPath);
  UnitSize = requiredPositiveInt(root, "UnitSize", configPath);
  const int blockSize = requiredPositiveInt(root, "BlockSize", configPath);
  BlockSize = static_cast<unsigned int>(blockSize);
  z = requiredPositiveInt(root, "z", configPath);
  CodeType = requiredElement(root, "CodeType", configPath)->GetText();

  if (CodeType == "UniLRC") {
    alpha = requiredPositiveInt(root, "alpha", configPath);
    const long long derivedK = 1LL * alpha * z * z - 1LL * alpha * z;
    const long long derivedR = 1LL * alpha * z;
    if (derivedK <= 0 || derivedK > std::numeric_limits<int>::max() ||
        derivedR > std::numeric_limits<int>::max())
      throw std::runtime_error(
          "Invalid derived UniLRC parameters: k=" + std::to_string(derivedK) +
          ", r=" + std::to_string(derivedR));
    k = static_cast<int>(derivedK);
    r = static_cast<int>(derivedR);
  } else {
    k = requiredPositiveInt(root, "k", configPath);
    r = requiredPositiveInt(root, "r", configPath);
  }
  const long long width = 1LL * k + r + z;
  if (width > std::numeric_limits<int>::max())
    throw std::runtime_error("Stripe width exceeds integer range");
  n = static_cast<int>(width);

  NodeNum = requiredPositiveInt(root, "NodeNum", configPath);
  RepairConcurrency = 1;
  if (const auto *element = root->FirstChildElement("RepairConcurrency")) {
    int value = 0;
    const char *text = element->GetText();
    if (text == nullptr ||
        element->QueryIntText(&value) != tinyxml2::XML_SUCCESS || value <= 0)
      throw std::runtime_error(
          "Invalid configuration field 'RepairConcurrency': actual=" +
          std::string(text == nullptr ? "<empty>" : text) +
          ", required=positive integer");
    RepairConcurrency = value;
  }
  RepairStripeCount = 30;
  if (const auto *element = root->FirstChildElement("RepairStripeCount")) {
    int value = 0;
    const char *text = element->GetText();
    if (text == nullptr ||
        element->QueryIntText(&value) != tinyxml2::XML_SUCCESS || value <= 0)
      throw std::runtime_error(
          "Invalid configuration field 'RepairStripeCount': actual=" +
          std::string(text == nullptr ? "<empty>" : text) +
          ", required=positive integer");
    RepairStripeCount = value;
  }
  RepairPipelineSliceSize = 32768;
  if (const auto *element =
          root->FirstChildElement("RepairPipelineSliceSize")) {
    unsigned value = 0;
    const char *text = element->GetText();
    if (text == nullptr ||
        element->QueryUnsignedText(&value) != tinyxml2::XML_SUCCESS ||
        value == 0 || value > kRpMaxSliceSize)
      throw std::runtime_error(
          "Invalid configuration field 'RepairPipelineSliceSize': actual=" +
          std::string(text == nullptr ? "<empty>" : text) +
          ", required=1.." + std::to_string(kRpMaxSliceSize));
    RepairPipelineSliceSize = value;
  }
  RepairPprChecksum = true;
  if (const auto *element = root->FirstChildElement("RepairPprChecksum")) {
    const char *text = element->GetText();
    if (text == nullptr)
      throw std::runtime_error(
          "Invalid configuration field 'RepairPprChecksum': actual=<empty>, "
          "required=true|false");
    std::string value(text);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (value == "true" || value == "1")
      RepairPprChecksum = true;
    else if (value == "false" || value == "0")
      RepairPprChecksum = false;
    else
      throw std::runtime_error(
          "Invalid configuration field 'RepairPprChecksum': actual=" + value +
          ", required=true|false");
  }
  RepairRpChecksum = true;
  if (const auto *element = root->FirstChildElement("RepairRpChecksum")) {
    const char *text = element->GetText();
    if (text == nullptr)
      throw std::runtime_error(
          "Invalid configuration field 'RepairRpChecksum': actual=<empty>, "
          "required=true|false");
    std::string value(text);
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    if (value == "true" || value == "1")
      RepairRpChecksum = true;
    else if (value == "false" || value == "0")
      RepairRpChecksum = false;
    else
      throw std::runtime_error(
          "Invalid configuration field 'RepairRpChecksum': actual=" + value +
          ", required=true|false");
  }
  RepairTransport.clear();
  if (const auto *element = root->FirstChildElement("RepairTransport")) {
    const char *text = element->GetText();
    if (text == nullptr || std::string(text).empty())
      throw std::runtime_error("Invalid configuration field 'RepairTransport': actual=<empty>");
    RepairTransport = text;
    (void)parse_repair_transport(RepairTransport, "XML RepairTransport");
  }
  CoordinatorIP = requiredElement(root, "CoordinatorIP", configPath)->GetText();
  const tinyxml2::XMLElement *client = root->FirstChildElement("ClientIP");
  ClientIP = client && client->GetText() ? client->GetText() : "127.0.0.1";
  CoordinatorPort = requiredPositiveInt(root, "CoordinatorPort", configPath);
  AppendMode = requiredElement(root, "AppendMode", configPath)->GetText();
}

void Config::printConfigs() const {
  std::cout << "Configuration Parameters:" << std::endl;
  std::cout << "  AlignedSize: " << AlignedSize << " bytes" << std::endl;
  std::cout << "  UnitSize: " << UnitSize << " bytes" << std::endl;
  std::cout << "  BlockSize: " << BlockSize << " bytes" << std::endl;
  std::cout << "  alpha: " << alpha << std::endl;
  std::cout << "  z: " << z << std::endl;
  std::cout << "  n: " << n << std::endl;
  std::cout << "  k: " << k << std::endl;
  std::cout << "  r: " << r << std::endl;
  std::cout << "  (n, k, r, z): (" << n << ", " << k << ", " << r << ", " << z
            << ")" << std::endl;
  std::cout << "  NodeNum: " << NodeNum << " nodes" << std::endl;
  std::cout << "  RepairConcurrency: " << RepairConcurrency << std::endl;
  std::cout << "  RepairStripeCount: " << RepairStripeCount << std::endl;
  std::cout << "  RepairPipelineSliceSize: " << RepairPipelineSliceSize
            << " bytes" << std::endl;
  std::cout << "  RepairPprChecksum: "
            << (RepairPprChecksum ? "enabled" : "disabled") << std::endl;
  std::cout << "  RepairRpChecksum: "
            << (RepairRpChecksum ? "enabled" : "disabled") << std::endl;
  std::cout << "  RepairTransport: "
            << (RepairTransport.empty() ? "<entry default>" : RepairTransport)
            << std::endl;
  std::cout << "  CoordinatorIP: " << CoordinatorIP << std::endl;
  std::cout << "  ClientIP: " << ClientIP << std::endl;
  std::cout << "  CoordinatorPort: " << CoordinatorPort << std::endl;
  std::cout << "  AppendMode: " << AppendMode << std::endl;
  std::cout << "  CodeType: " << CodeType << std::endl;
}
} // namespace ECProject
