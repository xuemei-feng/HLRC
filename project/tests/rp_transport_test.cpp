#include "rp_transport.h"
#include <iostream>
#include <stdexcept>
#include <vector>
using namespace ECProject;
namespace {
void check(bool c, const char *m) {
  if (!c)
    throw std::runtime_error(m);
}
RpFrameMetadata data() {
  RpFrameMetadata m;
  m.type = RpFrameType::Data;
  m.session_id = 1;
  m.task_id = 2;
  m.attempt_id = 3;
  m.stripe_id = 4;
  m.logical_block_size = 10;
  m.slice_offset = 4;
  m.stage_index = 5;
  m.sender_node_id = 6;
  m.slice_index = 1;
  m.slice_count = 3;
  return m;
}
void roundtrip() {
  std::vector<uint8_t> payload{1, 2, 3};
  auto m = data();
  auto crc = RpPayloadChecksum(payload.data(), payload.size());
  auto h = EncodeRpFrameHeader(m, payload.size(), crc);
  RpFrameMetadata out;
  uint32_t len = 0, sum = 0;
  check(DecodeRpFrameHeader(h.data(), h.size(), out, len, sum), "data decode");
  check(out.attempt_id == 3 && out.slice_offset == 4 && len == 3 && sum == crc,
        "data fields");
  m.type = RpFrameType::End;
  m.slice_offset = 10;
  m.slice_index = 3;
  h = EncodeRpFrameHeader(m, 0, 0);
  check(DecodeRpFrameHeader(h.data(), h.size(), out, len, sum) &&
            out.type == RpFrameType::End,
        "end decode");
  check(RpPayloadChecksum(reinterpret_cast<const uint8_t *>("123456789"), 9) ==
            0xcbf43926U,
        "known crc");
  payload[0] ^= 1;
  check(RpPayloadChecksum(payload.data(), payload.size()) != crc,
        "changed crc");
}
void bad() {
  auto m = data();
  std::string e;
  uint32_t l = 0, s = 0;
  check(!DecodeRpFrameHeader(nullptr, 80, m, l, s, &e), "null");
  auto h = EncodeRpFrameHeader(m, 1, 1);
  check(!DecodeRpFrameHeader(h.data(), 79, m, l, s), "size");
  h[0] ^= 1;
  check(!DecodeRpFrameHeader(h.data(), 80, m, l, s), "magic");
  h = EncodeRpFrameHeader(data(), 1, 1);
  h[5] = 3;
  check(!DecodeRpFrameHeader(h.data(), 80, m, l, s), "version");
  h = EncodeRpFrameHeader(data(), 1, 1);
  h[7] = 9;
  check(!DecodeRpFrameHeader(h.data(), 80, m, l, s), "type");
  auto no_checksum = data();
  no_checksum.flags = 0;
  h = EncodeRpFrameHeader(no_checksum, 1, 0);
  check(DecodeRpFrameHeader(h.data(), 80, m, l, s) && m.flags == 0,
        "checksum disabled");
  h[6] |= 4;
  check(!DecodeRpFrameHeader(h.data(), 80, m, l, s), "unknown flags");
  auto reject = [&](RpFrameMetadata x, uint32_t n, uint32_t c,
                    const char *msg) {
    check(!ValidateRpFrameShape(x, n, c), msg);
  };
  m = data();
  m.session_id = 0;
  reject(m, 1, 1, "session");
  m = data();
  m.task_id = 0;
  reject(m, 1, 1, "task");
  m = data();
  m.attempt_id = 0;
  reject(m, 1, 1, "attempt");
  m = data();
  m.logical_block_size = 0;
  reject(m, 1, 1, "logical");
  m = data();
  m.stage_index = UINT32_MAX;
  reject(m, 1, 1, "stage");
  m = data();
  m.sender_node_id = -1;
  reject(m, 1, 1, "sender");
  m = data();
  m.slice_count = 0;
  reject(m, 1, 1, "count");
  m = data();
  m.slice_index = 3;
  reject(m, 1, 1, "index");
  m = data();
  m.slice_offset = 11;
  reject(m, 1, 1, "offset");
  m = data();
  reject(m, 0, 0, "zero length");
  reject(m, kRpMaxSliceSize + 1, 0, "large length");
  m = data();
  m.type = RpFrameType::End;
  reject(m, 1, 0, "end payload");
  m.slice_offset = 10;
  m.slice_index = 3;
  reject(m, 0, 1, "end checksum");
}
} // namespace
int main() {
  try {
    roundtrip();
    bad();
    std::cout << "rp_transport_test passed\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
  }
}
