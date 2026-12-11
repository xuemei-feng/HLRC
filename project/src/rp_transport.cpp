#include "rp_transport.h"

#include <limits>

namespace ECProject {
namespace {
void Put16(uint8_t *p, uint16_t v) {
  p[0] = v >> 8;
  p[1] = v;
}
void Put32(uint8_t *p, uint32_t v) {
  for (int i = 3; i >= 0; --i)
    *p++ = v >> (i * 8);
}
void Put64(uint8_t *p, uint64_t v) {
  for (int i = 7; i >= 0; --i)
    *p++ = v >> (i * 8);
}
uint16_t Get16(const uint8_t *p) {
  return uint16_t(uint16_t(p[0]) << 8 | p[1]);
}
uint32_t Get32(const uint8_t *p) {
  uint32_t v = 0;
  for (int i = 0; i < 4; ++i)
    v = v << 8 | p[i];
  return v;
}
uint64_t Get64(const uint8_t *p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i)
    v = v << 8 | p[i];
  return v;
}
void Error(std::string *e, const char *m) {
  if (e)
    *e = m;
}
} // namespace

uint32_t RpPayloadChecksum(const uint8_t *data, size_t size) {
  if (!data && size != 0)
    return 0;
  uint32_t crc = 0xffffffffU;
  for (size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b)
      crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
  }
  return ~crc;
}

bool ValidateRpFrameShape(const RpFrameMetadata &m, uint32_t length,
                          uint32_t checksum, std::string *error) {
  if (!m.session_id || !m.task_id || !m.attempt_id) {
    Error(error, "RP session, task, and attempt IDs must be non-zero");
    return false;
  }
  if (!m.logical_block_size || !m.slice_count) {
    Error(error, "RP logical size and slice count must be non-zero");
    return false;
  }
  if (m.stage_index == std::numeric_limits<uint32_t>::max()) {
    Error(error, "RP stage index is invalid");
    return false;
  }
  if (m.sender_node_id < 0) {
    Error(error, "RP sender node is invalid");
    return false;
  }
  if (m.type == RpFrameType::Data) {
    if (!length || length > kRpMaxSliceSize) {
      Error(error, "RP data payload length is invalid");
      return false;
    }
    if (m.slice_index >= m.slice_count) {
      Error(error, "RP data slice index is invalid");
      return false;
    }
    if (m.slice_offset > m.logical_block_size ||
        length > m.logical_block_size - m.slice_offset) {
      Error(error, "RP data slice range is invalid");
      return false;
    }
  } else if (m.type == RpFrameType::End) {
    if (length || m.slice_offset != m.logical_block_size ||
        m.slice_index != m.slice_count || checksum) {
      Error(error, "RP end frame shape is invalid");
      return false;
    }
  } else {
    Error(error, "unsupported RP frame type");
    return false;
  }
  return true;
}

std::array<uint8_t, kRpFrameHeaderSize>
EncodeRpFrameHeader(const RpFrameMetadata &m, uint32_t length,
                    uint32_t checksum) {
  std::array<uint8_t, kRpFrameHeaderSize> o{};
  Put32(o.data(), kRpFrameMagic);
  Put16(o.data() + 4, kRpFrameVersion);
  Put16(o.data() + 6, static_cast<uint16_t>(m.type) | (m.flags << 8));
  Put64(o.data() + 8, m.session_id);
  Put64(o.data() + 16, m.task_id);
  Put64(o.data() + 24, m.attempt_id);
  Put64(o.data() + 32, m.stripe_id);
  Put64(o.data() + 40, m.logical_block_size);
  Put64(o.data() + 48, m.slice_offset);
  Put32(o.data() + 56, m.stage_index);
  Put32(o.data() + 60, static_cast<uint32_t>(m.sender_node_id));
  Put32(o.data() + 64, m.slice_index);
  Put32(o.data() + 68, m.slice_count);
  Put32(o.data() + 72, length);
  Put32(o.data() + 76, checksum);
  return o;
}

bool DecodeRpFrameHeader(const uint8_t *data, size_t size, RpFrameMetadata &m,
                         uint32_t &length, uint32_t &checksum,
                         std::string *error) {
  if (!data) {
    Error(error, "RP header pointer is null");
    return false;
  }
  if (size != kRpFrameHeaderSize) {
    Error(error, "RP header size is invalid");
    return false;
  }
  if (Get32(data) != kRpFrameMagic) {
    Error(error, "invalid RP magic");
    return false;
  }
  if (Get16(data + 4) != kRpFrameVersion) {
    Error(error, "unsupported RP version");
    return false;
  }
  const uint16_t type_and_flags = Get16(data + 6);
  const uint16_t type = type_and_flags & 0x00ffU;
  m.flags = type_and_flags >> 8;
  if (type != 1 && type != 2) {
    Error(error, "unsupported RP frame type");
    return false;
  }
  if ((m.flags & ~kRpKnownFlags) != 0) {
    Error(error, "unsupported RP flags");
    return false;
  }
  m.type = static_cast<RpFrameType>(type);
  m.session_id = Get64(data + 8);
  m.task_id = Get64(data + 16);
  m.attempt_id = Get64(data + 24);
  m.stripe_id = Get64(data + 32);
  m.logical_block_size = Get64(data + 40);
  m.slice_offset = Get64(data + 48);
  m.stage_index = Get32(data + 56);
  m.sender_node_id = static_cast<int32_t>(Get32(data + 60));
  m.slice_index = Get32(data + 64);
  m.slice_count = Get32(data + 68);
  length = Get32(data + 72);
  checksum = Get32(data + 76);
  return ValidateRpFrameShape(m, length, checksum, error);
}

} // namespace ECProject
