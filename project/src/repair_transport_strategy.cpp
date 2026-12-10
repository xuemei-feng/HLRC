#include "repair_transport_strategy.h"
#include "rp_transport.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace ECProject {
namespace {
std::string normalized(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return value;
}
} // namespace

RepairTransport parse_repair_transport(const std::string &value,
                                       const std::string &source) {
  const std::string lower = normalized(value);
  if (lower == "centralized")
    return RepairTransport::Centralized;
  if (lower == "ppr")
    return RepairTransport::Ppr;
  if (lower == "rp")
    return RepairTransport::Rp;
  throw std::invalid_argument("Invalid repair transport from " + source +
                              ": value='" + value +
                              "', expected centralized, ppr, or rp");
}

std::string to_string(RepairTransport transport) {
  switch (transport) {
  case RepairTransport::Centralized:
    return "centralized";
  case RepairTransport::Ppr:
    return "ppr";
  case RepairTransport::Rp:
    return "rp";
  }
  throw std::invalid_argument("Unknown repair transport enum value");
}

bool repair_transport_supports(RepairTransport transport,
                               RepairOperationShape shape) {
  switch (transport) {
  case RepairTransport::Centralized:
    return true;
  case RepairTransport::Ppr:
    return shape == RepairOperationShape::SingleBlock ||
           shape == RepairOperationShape::DoubleBlock ||
           shape == RepairOperationShape::FullNode;
  case RepairTransport::Rp:
    return shape == RepairOperationShape::SingleBlock ||
           shape == RepairOperationShape::FullNode;
  }
  return false;
}

uint32_t resolve_repair_pipeline_slice_size(RepairTransport transport,
                                               uint32_t requested,
                                               uint32_t configured) {
  if (transport != RepairTransport::Rp) {
    if (requested != 0)
      throw std::invalid_argument(
          "rp slice size is only valid with RP transport");
    return 0;
  }
  const uint32_t effective = requested != 0 ? requested : configured;
  if (effective == 0 || effective > kRpMaxSliceSize)
    throw std::invalid_argument(
        "RP slice size must be in range 1.." +
        std::to_string(kRpMaxSliceSize) + " bytes");
  return effective;
}

RepairTransport select_repair_transport(
    const std::string &request_value, const std::string &environment_value,
    const std::string &xml_value, RepairTransport compatibility_default) {
  if (!request_value.empty())
    return parse_repair_transport(request_value, "request");
  if (!environment_value.empty())
    return parse_repair_transport(environment_value,
                                  "HLRC_REPAIR_TRANSPORT environment variable");
  if (!xml_value.empty())
    return parse_repair_transport(xml_value, "XML RepairTransport");
  return compatibility_default;
}

} // namespace ECProject
