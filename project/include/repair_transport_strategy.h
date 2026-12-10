#ifndef REPAIR_TRANSPORT_STRATEGY_H
#define REPAIR_TRANSPORT_STRATEGY_H

#include <cstdint>
#include <string>

namespace ECProject {

enum class RepairTransport { Centralized, Ppr, Rp };
enum class RepairOperationShape { SingleBlock, DoubleBlock, FullNode };

RepairTransport parse_repair_transport(const std::string &value,
                                       const std::string &source);
std::string to_string(RepairTransport transport);
bool repair_transport_supports(RepairTransport transport,
                               RepairOperationShape shape);
uint32_t resolve_repair_pipeline_slice_size(RepairTransport transport,
                                            uint32_t requested,
                                            uint32_t configured);

// Empty values are ignored in priority order. The default is used only when
// request, environment, and XML values are all empty.
RepairTransport select_repair_transport(
    const std::string &request_value, const std::string &environment_value,
    const std::string &xml_value, RepairTransport compatibility_default);

} // namespace ECProject

#endif
