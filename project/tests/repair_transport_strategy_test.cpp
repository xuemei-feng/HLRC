#include "repair_transport_strategy.h"

#include <cassert>
#include <stdexcept>
#include <string>

using namespace ECProject;

int main() {
  assert(parse_repair_transport("CENTRALIZED", "test") ==
         RepairTransport::Centralized);
  assert(parse_repair_transport("PpR", "test") == RepairTransport::Ppr);
  assert(parse_repair_transport("rp", "test") == RepairTransport::Rp);
  assert(to_string(RepairTransport::Centralized) == "centralized");
  assert(to_string(RepairTransport::Ppr) == "ppr");
  assert(to_string(RepairTransport::Rp) == "rp");

  assert(select_repair_transport("rp", "centralized", "ppr",
                                 RepairTransport::Centralized) ==
         RepairTransport::Rp);
  assert(select_repair_transport("", "centralized", "ppr",
                                 RepairTransport::Ppr) ==
         RepairTransport::Centralized);
  assert(select_repair_transport("", "", "ppr",
                                 RepairTransport::Centralized) ==
         RepairTransport::Ppr);
  assert(select_repair_transport("", "", "",
                                 RepairTransport::Centralized) ==
         RepairTransport::Centralized);

  assert(repair_transport_supports(RepairTransport::Centralized,
                                   RepairOperationShape::SingleBlock));
  assert(repair_transport_supports(RepairTransport::Ppr,
                                   RepairOperationShape::DoubleBlock));
  assert(repair_transport_supports(RepairTransport::Ppr,
                                   RepairOperationShape::FullNode));
  assert(repair_transport_supports(RepairTransport::Rp,
                                   RepairOperationShape::SingleBlock));
  assert(repair_transport_supports(RepairTransport::Rp,
                                   RepairOperationShape::FullNode));
  assert(!repair_transport_supports(RepairTransport::Rp,
                                    RepairOperationShape::DoubleBlock));

  assert(resolve_repair_pipeline_slice_size(RepairTransport::Rp, 16, 32) == 16);
  assert(resolve_repair_pipeline_slice_size(RepairTransport::Rp, 0, 32) == 32);
  assert(resolve_repair_pipeline_slice_size(RepairTransport::Rp, 1, 32) == 1);
  assert(resolve_repair_pipeline_slice_size(RepairTransport::Rp, 4194304, 32) ==
         4194304);
  assert(resolve_repair_pipeline_slice_size(RepairTransport::Ppr, 0, 32) == 0);
  for (const auto &entry : {std::pair{RepairTransport::Rp, 0U},
                            std::pair{RepairTransport::Rp, 4194305U},
                            std::pair{RepairTransport::Ppr, 16U},
                            std::pair{RepairTransport::Centralized, 16U}}) {
    try {
      (void)resolve_repair_pipeline_slice_size(entry.first, entry.second, 0);
      assert(false);
    } catch (const std::invalid_argument &) {
    }
  }

  try {
    (void)parse_repair_transport("tree", "request");
    assert(false);
  } catch (const std::invalid_argument &error) {
    const std::string message = error.what();
    assert(message.find("request") != std::string::npos);
    assert(message.find("tree") != std::string::npos);
  }
}
