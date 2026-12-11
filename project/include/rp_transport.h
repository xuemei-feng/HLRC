#ifndef RP_TRANSPORT_H
#define RP_TRANSPORT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ECProject {

constexpr uint32_t kRpFrameMagic = 0x52504631U;
constexpr uint16_t kRpFrameVersion = 2;
constexpr size_t kRpFrameHeaderSize = 80;
constexpr uint16_t kRpFlagChecksum = 1U << 0;
constexpr uint16_t kRpFlagStreamAck = 1U << 1;
constexpr uint16_t kRpKnownFlags = kRpFlagChecksum | kRpFlagStreamAck;
constexpr uint32_t kRpMaxSliceSize = 4U * 1024U * 1024U;

enum class RpFrameType : uint16_t { Data = 1, End = 2 };

struct RpFrameMetadata {
  RpFrameType type = RpFrameType::Data;
  uint64_t session_id = 0;
  uint64_t task_id = 0;
  uint64_t attempt_id = 0;
  uint64_t stripe_id = 0;
  uint64_t logical_block_size = 0;
  uint64_t slice_offset = 0;
  uint32_t stage_index = 0;
  int32_t sender_node_id = -1;
  uint32_t slice_index = 0;
  uint32_t slice_count = 0;
  uint16_t flags = kRpFlagChecksum;
};

uint32_t RpPayloadChecksum(const uint8_t *data, size_t size);
bool ValidateRpFrameShape(const RpFrameMetadata &metadata,
                          uint32_t payload_length, uint32_t checksum,
                          std::string *error = nullptr);
// Call ValidateRpFrameShape before encoding values from untrusted sources.
std::array<uint8_t, kRpFrameHeaderSize>
EncodeRpFrameHeader(const RpFrameMetadata &metadata, uint32_t payload_length,
                    uint32_t checksum);
bool DecodeRpFrameHeader(const uint8_t *data, size_t size,
                         RpFrameMetadata &metadata, uint32_t &payload_length,
                         uint32_t &checksum, std::string *error = nullptr);

} // namespace ECProject

#endif
