#ifndef PPR_EXECUTOR_H
#define PPR_EXECUTOR_H

#include "ppr_transport.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ECProject {

struct PprLeafRequest {
  PprPartialKey output;
  uint64_t stripe_id = 0;
  uint64_t block_size = 0;
  int source_node_id = -1;
  int source_block_id = -1;
  std::string source_key;
  uint8_t coefficient = 0;
};

struct PprForwardRequest {
  PprPartialKey input;
  uint64_t stripe_id = 0;
  uint32_t round = 0;
  uint64_t block_size = 0;
  int sender_node_id = -1;
  int receiver_node_id = -1;
  std::string receiver_ip;
  int receiver_port = -1;
};

struct PprReduceRequest {
  PprPartialKey incoming;
  std::optional<PprPartialKey> local_input;
  PprPartialKey output;
  uint64_t stripe_id = 0;
  uint32_t round = 0;
  uint64_t block_size = 0;
  int sender_node_id = -1;
  int receiver_node_id = -1;
  std::chrono::milliseconds timeout{0};
};

struct DoubleBlockPprLeafRequest {
  PprPartialKey output;
  uint64_t stripe_id = 0;
  uint64_t logical_block_size = 0;
  int source_node_id = -1;
  int source_block_id = -1;
  std::string source_key;
  std::array<uint8_t, 2> coefficients{};
};

struct DoubleBlockPprForwardRequest {
  PprPartialKey input;
  uint64_t stripe_id = 0;
  uint32_t round = 0;
  uint64_t logical_block_size = 0;
  int sender_node_id = -1;
  int receiver_node_id = -1;
  std::string receiver_ip;
  int receiver_port = -1;
};

struct DoubleBlockPprReduceRequest {
  PprPartialKey incoming;
  std::optional<PprPartialKey> local_input;
  PprPartialKey output;
  uint64_t stripe_id = 0;
  uint32_t round = 0;
  uint64_t logical_block_size = 0;
  int sender_node_id = -1;
  int receiver_node_id = -1;
  std::chrono::milliseconds timeout{0};
};

struct DoubleBlockPprFinalizeTarget {
  int failed_block_id = -1;
  std::string failed_block_key;
  int owner_node_id = -1;
  std::string owner_ip;
  int owner_port = -1;
};

struct DoubleBlockPprFinalizeRequest {
  PprPartialKey input;
  uint64_t logical_block_size = 0;
  int destination_node_id = -1;
  std::array<DoubleBlockPprFinalizeTarget, 2> targets;
};

struct PprFinalizeRequest {
  PprPartialKey input;
  uint64_t block_size = 0;
  int destination_node_id = -1;
  int failed_block_id = -1;
  std::string failed_block_key;
  std::string owner_ip;
  int owner_port = -1;
};

bool PprGfMultiply(const std::vector<uint8_t> &input, uint8_t coefficient,
                   std::vector<uint8_t> &output);
bool PprGfMultiplyTwoOutputs(
    const std::vector<uint8_t> &input,
    const std::array<uint8_t, 2> &coefficients,
    std::vector<uint8_t> &output);
bool PprXorInPlace(std::vector<uint8_t> &destination,
                   const std::vector<uint8_t> &source);
bool PprXor(const std::vector<uint8_t> &left,
            const std::vector<uint8_t> &right,
            std::vector<uint8_t> &output);

}  // namespace ECProject

#endif
