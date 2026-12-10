#ifndef PPR_TRANSPORT_H
#define PPR_TRANSPORT_H

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ECProject {

constexpr uint32_t kPprFrameMagic = 0x50505231U;
constexpr uint16_t kPprFrameVersion = 2;
constexpr size_t kPprFrameHeaderSize = 64;
constexpr uint32_t kPprMaxPayloadSize = 64U * 1024U * 1024U;
constexpr uint16_t kPprFlagChecksum = 1U << 0;
constexpr uint16_t kPprKnownFlags = kPprFlagChecksum;

enum class PprFrameType : uint16_t { Partial = 1 };

enum class PprPartialKind : uint16_t {
  SingleBlock = 1,
  DoubleBlockShared = 2,
};

struct PprPartialKey {
  uint64_t session_id = 0;
  uint64_t task_id = 0;
  uint32_t partial_id = 0;

  bool operator<(const PprPartialKey &other) const {
    if (session_id != other.session_id) return session_id < other.session_id;
    if (task_id != other.task_id) return task_id < other.task_id;
    return partial_id < other.partial_id;
  }
};

struct PprPartialMetadata {
  uint64_t session_id = 0;
  uint64_t task_id = 0;
  uint64_t stripe_id = 0;
  uint32_t round = 0;
  uint32_t partial_id = 0;
  int32_t sender_node_id = -1;
  PprPartialKind kind = PprPartialKind::SingleBlock;
  uint64_t logical_block_size = 0;
  uint16_t flags = kPprFlagChecksum;
};

struct PprPartial {
  PprPartialMetadata metadata;
  std::vector<uint8_t> payload;
};

enum class PprWaitResult { Received, Timeout, Aborted, Shutdown };

bool ValidatePprPartialShape(PprPartialKind kind, uint64_t logical_block_size,
                             uint64_t payload_length,
                             std::string *error = nullptr);
uint32_t PprPayloadChecksum(const uint8_t *data, size_t size);
std::array<uint8_t, kPprFrameHeaderSize> EncodePprPartialHeader(
    const PprPartialMetadata &metadata, uint32_t payload_length,
    uint32_t checksum);
bool DecodePprPartialHeader(const uint8_t *data, size_t size,
                            PprPartialMetadata &metadata,
                            uint32_t &payload_length, uint32_t &checksum,
                            std::string *error = nullptr);

}  // namespace ECProject

#endif
