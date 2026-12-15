#include "wise_code/distributed_repair.h"
#include "wise_code/structure.h"
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
namespace ECProject::WiseCode::DistributedRepair {
namespace {
std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields; std::size_t begin = 0;
    while (true) { auto comma=line.find(',',begin); fields.push_back(line.substr(begin,comma==std::string::npos?comma:comma-begin)); if(comma==std::string::npos) return fields; begin=comma+1; }
}
template<class T> T number(const std::string& text, const char* name) {
    if(text.empty() || text.front()=='-') throw std::runtime_error(std::string("invalid ")+name);
    std::size_t used=0; auto value=std::stoull(text,&used); if(used!=text.size() || value>static_cast<unsigned long long>(std::numeric_limits<T>::max())) throw std::runtime_error(std::string("invalid ")+name); return static_cast<T>(value);
}
PlacementState state(const std::string& text) { if(text=="HEALTHY") return PlacementState::Healthy; if(text=="FAILED") return PlacementState::Failed; throw std::runtime_error("invalid placement state"); }
void no_csv_controls(const std::string& value) { if(value.empty() || value.find_first_of(",\r\n")!=std::string::npos) throw std::runtime_error("CSV field is empty or contains a delimiter"); }
}
std::string Endpoint::address() const { return host+":"+std::to_string(port); }
bool safe_relative_path(const fs::path& path) { if(path.empty()||path.is_absolute()) return false; auto normal=path.lexically_normal(); if(normal.empty()) return false; for(const auto& part:normal) if(part==".." || part=="." || part.empty()) return false; return true; }
fs::path resolve_beneath(const fs::path& root, const std::string& relative) { fs::path p(relative); if(!safe_relative_path(p)) throw std::runtime_error("unsafe relative path"); auto base=fs::absolute(root).lexically_normal(); auto result=(base/p).lexically_normal(); auto mismatch=std::mismatch(base.begin(),base.end(),result.begin(),result.end()); if(mismatch.first!=base.end()) throw std::runtime_error("path escapes storage root"); return result; }
NodeCatalog NodeCatalog::load(const fs::path& path) { std::ifstream in(path); if(!in) throw std::runtime_error("cannot open node catalog"); std::string line; if(!std::getline(in,line)||line!="node_id,host,port") throw std::runtime_error("invalid node catalog header"); NodeCatalog out; while(std::getline(in,line)){if(line.empty())continue;auto f=split(line);if(f.size()!=3)throw std::runtime_error("invalid node catalog row");NodeRecord r{number<std::uint32_t>(f[0],"node_id"),{f[1],number<std::uint16_t>(f[2],"port")}};no_csv_controls(r.endpoint.host);if(!r.endpoint.port||!out.records_.emplace(r.node_id,r).second)throw std::runtime_error("invalid or duplicate node");} return out; }
NodeRecord NodeCatalog::get(std::uint32_t node) const { auto i=records_.find(node);if(i==records_.end())throw std::runtime_error("node not found");return i->second; }
std::vector<NodeRecord> NodeCatalog::snapshot() const { std::vector<NodeRecord> out;for(auto& x:records_)out.push_back(x.second);return out; }
void DistributedPlacementCatalog::add(DistributedPlacementRecord r){if(r.chunk_index>=Structure::kN||!safe_relative_path(r.relative_path)||r.host.empty()||!r.port)throw std::runtime_error("invalid placement record");no_csv_controls(r.host);no_csv_controls(r.relative_path);if(!records_.emplace(std::make_pair(r.stripe_id,r.chunk_index),std::move(r)).second)throw std::runtime_error("duplicate placement");}
DistributedPlacementCatalog DistributedPlacementCatalog::load(const fs::path& path){std::ifstream in(path);if(!in)throw std::runtime_error("cannot open placement");std::string line;if(!std::getline(in,line)||line!="stripe_id,chunk_index,node_id,host,port,relative_path,version,state")throw std::runtime_error("invalid placement header");DistributedPlacementCatalog out;while(std::getline(in,line)){if(line.empty())continue;auto f=split(line);if(f.size()!=8)throw std::runtime_error("invalid placement row");out.add({number<std::uint64_t>(f[0],"stripe_id"),number<std::uint32_t>(f[1],"chunk_index"),number<std::uint32_t>(f[2],"node_id"),f[3],number<std::uint16_t>(f[4],"port"),f[5],number<std::uint64_t>(f[6],"version"),state(f[7])});}out.validate();return out;}
DistributedPlacementRecord DistributedPlacementCatalog::get(std::uint64_t stripe,std::uint32_t chunk)const{auto i=records_.find({stripe,chunk});if(i==records_.end())throw std::runtime_error("placement not found");return i->second;}
std::vector<DistributedPlacementRecord> DistributedPlacementCatalog::snapshot()const{std::vector<DistributedPlacementRecord> out;for(auto&x:records_)out.push_back(x.second);return out;}
std::vector<DistributedPlacementRecord> DistributedPlacementCatalog::query_node(std::uint32_t node)const{std::vector<DistributedPlacementRecord> out;for(auto&r:snapshot())if(r.node_id==node)out.push_back(r);return out;}
void DistributedPlacementCatalog::validate()const{std::map<std::uint64_t,std::set<std::uint32_t>> chunks,nodes;for(auto&r:snapshot()){if(!safe_relative_path(r.relative_path)||r.host.empty()||!r.port)throw std::runtime_error("invalid placement");if(!chunks[r.stripe_id].insert(r.chunk_index).second||!nodes[r.stripe_id].insert(r.node_id).second)throw std::runtime_error("duplicate stripe chunk or node");}for(auto&x:chunks)if(x.second.size()!=Structure::kN)throw std::runtime_error("each stripe must contain the configured number of chunks");}
void DistributedPlacementCatalog::commit(std::uint64_t s,std::uint32_t c,std::uint32_t old,std::uint64_t version,const NodeRecord& target,std::string path){auto i=records_.find({s,c});if(i==records_.end()||i->second.node_id!=old||i->second.version!=version)throw std::runtime_error("stale placement commit");for(auto&x:records_)if(x.second.stripe_id==s&&x.second.chunk_index!=c&&x.second.node_id==target.node_id)throw std::runtime_error("replacement node conflict");if(!safe_relative_path(path))throw std::runtime_error("unsafe replacement path");i->second.node_id=target.node_id;i->second.host=target.endpoint.host;i->second.port=target.endpoint.port;i->second.relative_path=std::move(path);++i->second.version;i->second.state=PlacementState::Healthy;validate();}
void DistributedPlacementCatalog::commit_in_place(std::uint64_t s,std::uint32_t c,std::uint32_t node,std::uint64_t version,std::string path){auto i=records_.find({s,c});if(i==records_.end()||i->second.node_id!=node||i->second.version!=version)throw std::runtime_error("stale in-place placement commit");if(!safe_relative_path(path)||path!=i->second.relative_path)throw std::runtime_error("in-place repair path changed");++i->second.version;i->second.state=PlacementState::Healthy;validate();}
void DistributedPlacementCatalog::export_atomic(const fs::path& path)const{auto tmp=fs::path(path.string()+".tmp."+std::to_string(::getpid()));{std::ofstream out(tmp,std::ios::trunc);if(!out)throw std::runtime_error("cannot write placement temp");out<<"stripe_id,chunk_index,node_id,host,port,relative_path,version,state\n";for(auto&r:snapshot())out<<r.stripe_id<<','<<r.chunk_index<<','<<r.node_id<<','<<r.host<<','<<r.port<<','<<r.relative_path<<','<<r.version<<','<<(r.state==PlacementState::Healthy?"HEALTHY":"FAILED")<<'\n';out.flush();if(!out)throw std::runtime_error("cannot flush placement temp");}int fd=::open(tmp.c_str(),O_RDONLY);if(fd<0||::fsync(fd)!=0){if(fd>=0)::close(fd);throw std::system_error(errno,std::generic_category(),"fsync placement");}::close(fd);fs::rename(tmp,path);}
std::string replacement_relative_path(std::uint32_t node,std::uint64_t stripe,std::uint32_t chunk){std::ostringstream o;o<<"node_"<<std::setw(3)<<std::setfill('0')<<node<<"/stripe_"<<std::setw(6)<<stripe<<"_chunk_"<<std::setw(3)<<chunk<<".bin.replacement";return o.str();}

PipelineRoute build_pipeline_route(
    const SingleRepair::Repairer& repairer, std::size_t lost,
    const DistributedPlacementCatalog& placement, const NodeCatalog& nodes,
    std::uint64_t stripe, std::uint32_t replacement_node) {
    PipelineRoute route;
    const auto lost_position = Structure::chunk_position(lost);
    for (std::size_t candidate = 0; candidate < Structure::kN; ++candidate) {
        if (candidate == lost ||
            Structure::chunk_position(candidate).template_position !=
                lost_position.template_position) continue;
        const auto record = placement.get(stripe, static_cast<std::uint32_t>(candidate));
        if (record.state != PlacementState::Healthy) continue;
        route.participants.push_back({record.node_id, {record.host, record.port}, false, {}});
    }
    const auto target = nodes.get(replacement_node);
    route.participants.push_back({replacement_node, target.endpoint, true, {}});
    const auto& inputs = repairer.pipeline_inputs(lost);
    std::vector<std::size_t> loads(route.participants.size(), 0U);
    std::size_t input = 0U;
    while (input < inputs.size()) {
        const auto chunk = inputs[input].chunk;
        std::size_t end = input;
        while (end < inputs.size() && inputs[end].chunk == chunk) ++end;
        const auto owner = static_cast<std::size_t>(
            std::min_element(loads.begin(), loads.end()) - loads.begin());
        for (std::size_t index = input; index < end; ++index) {
            route.participants[owner].input_indices.push_back(index);
        }
        loads[owner] += end - input;
        input = end;
    }
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](std::uint64_t value) {
        for (unsigned i = 0; i < 8U; ++i) {
            hash ^= static_cast<std::uint8_t>(value >> (i * 8U));
            hash *= 1099511628211ULL;
        }
    };
    mix(Structure::kN); mix(Structure::kK); mix(Structure::kM); mix(Structure::kAlpha);
    mix(lost); mix(stripe); mix(replacement_node);
    for (const auto& participant : route.participants) {
        mix(participant.logical_node); mix(participant.target);
        for (const auto input : participant.input_indices) {
            mix(input); mix(inputs[input].chunk); mix(inputs[input].subchunk);
            for (const auto coefficient : inputs[input].outputs) mix(coefficient);
        }
    }
    std::ostringstream digest;
    digest << std::hex << std::setw(16) << std::setfill('0') << hash;
    route.digest = digest.str();
    return route;
}
}  // namespace ECProject::WiseCode::DistributedRepair
