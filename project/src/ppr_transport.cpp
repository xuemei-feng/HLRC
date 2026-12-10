#include "ppr_transport.h"

#include <limits>

namespace ECProject {
namespace {

void Put16(uint8_t *out, uint16_t value) {
  out[0] = static_cast<uint8_t>(value >> 8);
  out[1] = static_cast<uint8_t>(value);
}
void Put32(uint8_t *out, uint32_t value) {
  for (int i = 3; i >= 0; --i) *out++ = static_cast<uint8_t>(value >> (i * 8));
}
void Put64(uint8_t *out, uint64_t value) {
  for (int i = 7; i >= 0; --i) *out++ = static_cast<uint8_t>(value >> (i * 8));
}
uint16_t Get16(const uint8_t *in) {
  return static_cast<uint16_t>((static_cast<uint16_t>(in[0]) << 8) | in[1]);
}
uint32_t Get32(const uint8_t *in) {
  uint32_t value = 0;
  for (int i = 0; i < 4; ++i) value = (value << 8) | in[i];
  return value;
}
uint64_t Get64(const uint8_t *in) {
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value = (value << 8) | in[i];
  return value;
}
void SetError(std::string *error, const char *message) {
  if (error) *error = message;
}

}  // namespace

uint32_t PprPayloadChecksum(const uint8_t *data, size_t size) {
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}

bool ValidatePprPartialShape(PprPartialKind kind, uint64_t logical_block_size,
                             uint64_t payload_length, std::string *error) {
  if (logical_block_size == 0) {
    SetError(error, "PPR logical block size must be non-zero");
    return false;
  }
  uint64_t outputs = 0;
  if (kind == PprPartialKind::SingleBlock)
    outputs = 1;
  else if (kind == PprPartialKind::DoubleBlockShared)
    outputs = 2;
  else {
    SetError(error, "invalid PPR partial kind");
    return false;
  }
  if (logical_block_size > kPprMaxPayloadSize / outputs) {
    SetError(error, "PPR payload shape exceeds limit");
    return false;
  }
  const uint64_t expected = logical_block_size * outputs;
  if (payload_length != expected) {
    SetError(error, "PPR payload does not match shape");
    return false;
  }
  return true;
}

std::array<uint8_t, kPprFrameHeaderSize> EncodePprPartialHeader(
    const PprPartialMetadata &metadata, uint32_t payload_length,
    uint32_t checksum) {
  std::array<uint8_t, kPprFrameHeaderSize> out{};
  Put32(out.data(), kPprFrameMagic);
  Put16(out.data() + 4, kPprFrameVersion);
  Put16(out.data() + 6, static_cast<uint16_t>(PprFrameType::Partial));
  Put64(out.data() + 8, metadata.session_id);
  Put64(out.data() + 16, metadata.task_id);
  Put64(out.data() + 24, metadata.stripe_id);
  Put32(out.data() + 32, metadata.round);
  Put32(out.data() + 36, metadata.partial_id);
  Put32(out.data() + 40, static_cast<uint32_t>(metadata.sender_node_id));
  Put16(out.data() + 44, static_cast<uint16_t>(metadata.kind));
  Put16(out.data() + 46, metadata.flags);
  Put64(out.data() + 48, metadata.logical_block_size);
  Put32(out.data() + 56, payload_length);
  Put32(out.data() + 60, checksum);
  return out;
}

bool DecodePprPartialHeader(const uint8_t *data, size_t size,
                            PprPartialMetadata &metadata,
                            uint32_t &payload_length, uint32_t &checksum,
                            std::string *error) {
  if (!data || size != kPprFrameHeaderSize) {
    SetError(error, "invalid PPR header length");
    return false;
  }
  if (Get32(data) != kPprFrameMagic) {
    SetError(error, "invalid PPR magic");
    return false;
  }
  if (Get16(data + 4) != kPprFrameVersion) {
    SetError(error, "unsupported PPR version");
    return false;
  }
  if (Get16(data + 6) != static_cast<uint16_t>(PprFrameType::Partial)) {
    SetError(error, "unsupported PPR frame type");
    return false;
  }
  metadata.session_id = Get64(data + 8);
  metadata.task_id = Get64(data + 16);
  metadata.stripe_id = Get64(data + 24);
  metadata.round = Get32(data + 32);
  metadata.partial_id = Get32(data + 36);
  metadata.sender_node_id = static_cast<int32_t>(Get32(data + 40));
  metadata.kind = static_cast<PprPartialKind>(Get16(data + 44));
  metadata.flags = Get16(data + 46);
  if ((metadata.flags & ~kPprKnownFlags) != 0) {
    SetError(error, "unsupported PPR flags");
    return false;
  }
  metadata.logical_block_size = Get64(data + 48);
  payload_length = Get32(data + 56);
  checksum = Get32(data + 60);
  return ValidatePprPartialShape(metadata.kind, metadata.logical_block_size,
                                payload_length, error);
}

}  // namespace ECProject
