#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "wise_code/single_repair.h"

namespace ECProject::WiseCode::DistributedRepair {
namespace fs = std::filesystem;

enum class PlacementState { Healthy, Failed };
struct Endpoint { std::string host; std::uint16_t port{}; std::string address() const; };
struct NodeRecord { std::uint32_t node_id{}; Endpoint endpoint; };
struct DistributedPlacementRecord {
    std::uint64_t stripe_id{};
    std::uint32_t chunk_index{};
    std::uint32_t node_id{};
    std::string host;
    std::uint16_t port{};
    std::string relative_path;
    std::uint64_t version{1};
    PlacementState state{PlacementState::Healthy};
};
class NodeCatalog {
public:
    static NodeCatalog load(const fs::path&);
    NodeRecord get(std::uint32_t node) const;
    std::vector<NodeRecord> snapshot() const;
private:
    std::map<std::uint32_t, NodeRecord> records_;
};
class DistributedPlacementCatalog {
public:
    static DistributedPlacementCatalog load(const fs::path&);
    void add(DistributedPlacementRecord);
    DistributedPlacementRecord get(std::uint64_t stripe, std::uint32_t chunk) const;
    std::vector<DistributedPlacementRecord> query_node(std::uint32_t node) const;
    std::vector<DistributedPlacementRecord> snapshot() const;
    void validate() const;
    void commit(std::uint64_t stripe, std::uint32_t chunk, std::uint32_t old_node,
                std::uint64_t old_version, const NodeRecord& replacement, std::string relative_path);
    void commit_in_place(std::uint64_t stripe, std::uint32_t chunk,
                         std::uint32_t node, std::uint64_t old_version,
                         std::string relative_path);
    void export_atomic(const fs::path&) const;
private:
    std::map<std::pair<std::uint64_t, std::uint32_t>, DistributedPlacementRecord> records_;
};
bool safe_relative_path(const fs::path&);
fs::path resolve_beneath(const fs::path& root, const std::string& relative);
std::string replacement_relative_path(std::uint32_t node, std::uint64_t stripe, std::uint32_t chunk);
struct PipelineParticipant {
    std::uint32_t logical_node{};
    Endpoint endpoint;
    bool target{};
    std::vector<std::size_t> input_indices;
};
struct PipelineRoute {
    std::vector<PipelineParticipant> participants;
    std::string digest;
};
PipelineRoute build_pipeline_route(
    const SingleRepair::Repairer&, std::size_t lost,
    const DistributedPlacementCatalog&, const NodeCatalog&,
    std::uint64_t stripe, std::uint32_t replacement_node);
}  // namespace ECProject::WiseCode::DistributedRepair
