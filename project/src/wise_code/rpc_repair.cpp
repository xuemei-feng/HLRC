#include "wise_code/rpc_repair.h"
#include "wise_code/structure.h"
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <thread>
#include <stdexcept>
#include <system_error>
#include <unistd.h>
namespace ECProject::WiseCode::RpcRepair {
namespace {
constexpr int kMaxMessageBytes = 64 * 1024 * 1024;
struct Fd {
    explicit Fd(int descriptor) : value(descriptor) {}
    ~Fd() { if (value >= 0) ::close(value); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : value(other.value) { other.value = -1; }
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            if (value >= 0) ::close(value);
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    int value = -1;
};
Fd open_fd(const fs::path& p,int f,mode_t m=0){ int v=m ? ::open(p.c_str(), f, m) : ::open(p.c_str(), f); if(v<0) throw std::system_error(errno,std::generic_category(),"open "+p.string()); return Fd(v); }
std::size_t pread_all(int fd,char* p,std::size_t n,std::uint64_t o){std::size_t d=0,c=0;while(d<n){auto r=::pread(fd,p+d,n-d,o+d);++c;if(r<0&&errno==EINTR)continue;if(r<=0)throw std::system_error(r<0?errno:EIO,std::generic_category(),"pread");d+=r;}return c;}
std::size_t write_all(int fd,const char* p,std::size_t n){std::size_t d=0,c=0;while(d<n){auto r=::write(fd,p+d,n-d);++c;if(r<0&&errno==EINTR)continue;if(r<=0)throw std::system_error(r<0?errno:EIO,std::generic_category(),"write");d+=r;}return c;}
grpc::Status invalid(const std::string&m){return{grpc::StatusCode::INVALID_ARGUMENT,m};}
}
std::uint64_t bandwidth_bytes_per_second(std::uint64_t kbit_per_second) {
    if (kbit_per_second > std::numeric_limits<std::uint64_t>::max() / 1000U)
        throw std::invalid_argument("bandwidth kbit/s is too large");
    return kbit_per_second * 1000U / 8U;
}
AggregateBandwidthLimiter::AggregateBandwidthLimiter(std::uint64_t rate) { set_rate(rate); }
void AggregateBandwidthLimiter::set_rate(std::uint64_t rate) {
    std::lock_guard<std::mutex> lock(mutex_);
    kbit_per_second_ = rate;
    bytes_per_second_ = bandwidth_bytes_per_second(rate);
    scheduled_bytes_ = 0;
    epoch_ = Clock::now();
}
void AggregateBandwidthLimiter::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    scheduled_bytes_ = 0;
    epoch_ = Clock::now();
}
std::chrono::system_clock::time_point AggregateBandwidthLimiter::reserve_system_deadline(std::uint64_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (bytes_per_second_ == 0 || bytes == 0) return std::chrono::system_clock::now();
    if (bytes > std::numeric_limits<std::uint64_t>::max() - scheduled_bytes_)
        throw std::overflow_error("bandwidth limiter payload counter overflow");
    const auto now_steady = Clock::now();
    const auto now_system = std::chrono::system_clock::now();
    if (scheduled_bytes_ == 0) epoch_ = now_steady;
    scheduled_bytes_ += bytes;
    const long double nanoseconds = static_cast<long double>(scheduled_bytes_) * 1000000000.0L /
                                    static_cast<long double>(bytes_per_second_);
    if (nanoseconds > static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
        throw std::overflow_error("bandwidth limiter schedule overflow");
    const auto steady_deadline = epoch_ + std::chrono::nanoseconds(static_cast<std::int64_t>(nanoseconds));
    return now_system + std::chrono::duration_cast<std::chrono::system_clock::duration>(steady_deadline - now_steady);
}
void AggregateBandwidthLimiter::pace(std::uint64_t bytes) {
    std::this_thread::sleep_until(reserve_system_deadline(bytes));
}
std::uint64_t AggregateBandwidthLimiter::configured_kbit_per_second() const { std::lock_guard<std::mutex> lock(mutex_); return kbit_per_second_; }
std::uint64_t AggregateBandwidthLimiter::configured_bytes_per_second() const { std::lock_guard<std::mutex> lock(mutex_); return bytes_per_second_; }
std::uint64_t AggregateBandwidthLimiter::scheduled_payload_bytes() const { std::lock_guard<std::mutex> lock(mutex_); return scheduled_bytes_; }
double AggregateBandwidthLimiter::theoretical_seconds() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bytes_per_second_ == 0 ? 0.0 : static_cast<double>(scheduled_bytes_) / static_cast<double>(bytes_per_second_);
}
PlacementCatalog::PlacementCatalog(fs::path r):root_(fs::absolute(std::move(r)).lexically_normal()){}
void PlacementCatalog::add(PlacementRecord r){if(r.chunk_index>=Structure::kN||r.relative_path.empty())throw std::invalid_argument("invalid placement");std::lock_guard<std::mutex>l(mutex_);if(!records_.emplace(std::make_pair(r.stripe_id,r.chunk_index),std::move(r)).second)throw std::invalid_argument("duplicate placement");}
PlacementRecord PlacementCatalog::get(std::uint64_t s,std::uint32_t c)const{std::lock_guard<std::mutex>l(mutex_);auto i=records_.find({s,c});if(i==records_.end())throw std::out_of_range("placement not found");return i->second;}
std::vector<PlacementRecord> PlacementCatalog::snapshot()const{std::lock_guard<std::mutex>l(mutex_);std::vector<PlacementRecord>v;for(auto&i:records_)v.push_back(i.second);return v;}
std::vector<PlacementRecord> PlacementCatalog::query_node(std::uint32_t n)const{std::vector<PlacementRecord>v;for(auto&r:snapshot())if(r.node_id==n)v.push_back(r);return v;}
fs::path PlacementCatalog::resolve(const PlacementRecord&r)const{fs::path p(r.relative_path);if(p.empty()||p.is_absolute())throw std::invalid_argument("unsafe placement path");p=p.lexically_normal();if(*p.begin()=="..")throw std::invalid_argument("unsafe placement path");return root_/p;}
void PlacementCatalog::validate()const{std::set<std::pair<std::uint64_t,std::uint32_t>>seen;for(auto&r:snapshot()){resolve(r);if(!seen.insert({r.stripe_id,r.node_id}).second)throw std::runtime_error("duplicate node in stripe");}}
void PlacementCatalog::commit(std::uint64_t s,std::uint32_t c,std::uint32_t on,std::uint64_t ov,std::uint32_t nn,std::string np){std::lock_guard<std::mutex>l(mutex_);auto i=records_.find({s,c});if(i==records_.end()||i->second.node_id!=on||i->second.version!=ov)throw std::runtime_error("stale placement commit");for(auto&x:records_)if(x.second.stripe_id==s&&x.second.chunk_index!=c&&x.second.node_id==nn)throw std::runtime_error("replacement node conflict");i->second.node_id=nn;i->second.relative_path=std::move(np);++i->second.version;i->second.state=PlacementState::Healthy;}
void PlacementCatalog::export_csv(const fs::path&p)const{std::ofstream o(p);if(!o)throw std::runtime_error("cannot export catalog");o<<"stripe_id,chunk_index,node_id,relative_path,version,state\n";for(auto&r:snapshot())o<<r.stripe_id<<','<<r.chunk_index<<','<<r.node_id<<','<<r.relative_path<<','<<r.version<<','<<(r.state==PlacementState::Healthy?"HEALTHY":"FAILED")<<'\n';}
std::string placement_relative_path(std::uint32_t n,std::uint64_t s,std::uint32_t c,bool r){std::ostringstream o;o<<"node_"<<std::setw(3)<<std::setfill('0')<<n<<"/stripe_"<<std::setw(6)<<s<<"_chunk_"<<std::setw(3)<<c<<".bin";if(r)o<<".rpc_replacement";return o.str();}
RepairService::RepairService(std::shared_ptr<PlacementCatalog>c,ServiceConfig x):catalog_(std::move(c)),config_(std::move(x)),read_limiter_(config_.read_bandwidth_kbit),write_limiter_(config_.write_bandwidth_kbit){}
void RepairService::set_failed_nodes(std::set<std::uint32_t> n) { std::lock_guard<std::mutex> l(mutex_); config_.failed_nodes = std::move(n); }
void RepairService::set_fail_reads(std::set<std::pair<std::uint64_t, std::uint32_t>> reads) { std::lock_guard<std::mutex> l(mutex_); config_.fail_reads = std::move(reads); }
void RepairService::set_delay_reads(std::map<std::pair<std::uint64_t, std::uint32_t>, std::chrono::milliseconds> reads) { std::lock_guard<std::mutex> l(mutex_); config_.delay_reads = std::move(reads); }
void RepairService::begin_round(){if(active_.load())throw std::logic_error("active reads");peak_=0;read_limiter_.reset();}
fs::path RepairService::replacement_path(std::uint64_t s,std::uint32_t c,std::uint32_t n)const{return catalog_->root()/placement_relative_path(n,s,c,true);}
void RepairService::begin_attempt(std::uint64_t s,std::uint32_t c,std::uint32_t n,const std::string&){begin_round();write_limiter_.reset();auto p=replacement_path(s,c,n);std::error_code e;fs::remove(p,e);fs::create_directories(p.parent_path());for(auto&i:fs::directory_iterator(p.parent_path(),e))if(i.path().filename().string().find(p.filename().string()+".tmp.")==0)fs::remove(i.path(),e);}
grpc::Status RepairService::ReadRanges(grpc::ServerContext*,const Proto::ReadRangesRequest*q,Proto::ReadRangesReply*a){if(q->chunk_index()>=Structure::kN||q->ranges().empty())return invalid("invalid read request");PlacementRecord r;try{r=catalog_->get(q->stripe_id(),q->chunk_index());}catch(...){return invalid("placement not found");}if(r.node_id!=q->logical_node_id()||r.state!=PlacementState::Healthy)return invalid("placement mismatch");ServiceConfig c;{std::lock_guard<std::mutex>l(mutex_);c=config_;}if(c.failed_nodes.count(q->logical_node_id())){++failed_reads_;return{grpc::StatusCode::FAILED_PRECONDITION,"node failed"};}auto key=std::make_pair(q->stripe_id(),q->logical_node_id());if(c.fail_reads.count(key))return{grpc::StatusCode::INTERNAL,"injected read failure"};if(auto i=c.delay_reads.find(key);i!=c.delay_reads.end())std::this_thread::sleep_for(i->second);std::uint64_t e=0;for(auto&x:q->ranges()){if(!x.length()||x.offset()>std::numeric_limits<std::uint64_t>::max()-x.length()||x.offset()+x.length()>c.chunk_bytes||x.offset()<e)return invalid("invalid ranges");e=x.offset()+x.length();}auto n=active_.fetch_add(1)+1,p=peak_.load();while(n>p&&!peak_.compare_exchange_weak(p,n)){}struct G{std::atomic<std::size_t>&a;~G(){--a;}}g{active_};try{auto fd=open_fd(catalog_->resolve(r),O_RDONLY);auto b=std::chrono::steady_clock::now();std::size_t bytes=0,ops=0;for(auto&x:q->ranges()){auto*y=a->add_payloads();y->resize(x.length());ops+=pread_all(fd.value,y->data(),y->size(),x.offset());bytes+=y->size();}a->set_storage_read_bytes(bytes);a->set_read_operations(ops);a->set_storage_read_seconds(std::chrono::duration<double>(std::chrono::steady_clock::now()-b).count());a->set_logical_node_id(q->logical_node_id());a->set_chunk_index(q->chunk_index());read_limiter_.pace(bytes);++reads_;return grpc::Status::OK;}catch(const std::exception&x){return{grpc::StatusCode::INTERNAL,x.what()};}}
grpc::Status RepairService::WriteReplacement(grpc::ServerContext*,const Proto::WriteReplacementRequest*q,Proto::WriteReplacementReply*a){++writes_;ServiceConfig c;{std::lock_guard<std::mutex>l(mutex_);c=config_;}if(q->chunk_index()>=Structure::kN||q->data().size()!=c.chunk_bytes||q->attempt_id().empty()||!c.replacement_nodes.count(q->replacement_node_id()))return invalid("invalid replacement request");try{auto p=replacement_path(q->stripe_id(),q->chunk_index(),q->replacement_node_id());fs::create_directories(p.parent_path());auto t=fs::path(p.string()+".tmp."+q->attempt_id());std::error_code e;fs::remove(t,e);auto fd=open_fd(t,O_WRONLY|O_CREAT|O_EXCL,0644);auto b=std::chrono::steady_clock::now();auto ops=write_all(fd.value,q->data().data(),q->data().size());auto w=std::chrono::steady_clock::now();double ss=0;if(q->sync_write()){auto sb=std::chrono::steady_clock::now();if(::fdatasync(fd.value))throw std::system_error(errno,std::generic_category(),"fdatasync");ss=std::chrono::duration<double>(std::chrono::steady_clock::now()-sb).count();}fs::rename(t,p);write_limiter_.pace(q->data().size());a->set_storage_write_bytes(q->data().size());a->set_write_operations(ops);a->set_write_seconds(std::chrono::duration<double>(w-b).count());a->set_sync_seconds(ss);a->set_path(p.string());a->set_ok(true);a->set_attempt_id(q->attempt_id());return grpc::Status::OK;}catch(const std::exception&x){return{grpc::StatusCode::INTERNAL,x.what()};}}
EmbeddedServer::EmbeddedServer(std::shared_ptr<PlacementCatalog>c,ServiceConfig x):service_(std::move(c),std::move(x)){grpc::ServerBuilder b;b.SetMaxReceiveMessageSize(kMaxMessageBytes);b.SetMaxSendMessageSize(kMaxMessageBytes);b.AddListeningPort("127.0.0.1:0",grpc::InsecureServerCredentials(),&port_);b.RegisterService(&service_);server_=b.BuildAndStart();if(!server_||!port_)throw std::runtime_error("server start failed");waiter_=std::thread([this]{server_->Wait();});}
EmbeddedServer::~EmbeddedServer(){if(server_)server_->Shutdown();if(waiter_.joinable())waiter_.join();}
std::string EmbeddedServer::address()const{return"127.0.0.1:"+std::to_string(port_);}
std::shared_ptr<grpc::Channel> connect_loopback(const std::string&a){grpc::ChannelArguments x;x.SetMaxReceiveMessageSize(kMaxMessageBytes);x.SetMaxSendMessageSize(kMaxMessageBytes);auto c=grpc::CreateCustomChannel(a,grpc::InsecureChannelCredentials(),x);if(!c->WaitForConnected(std::chrono::system_clock::now()+std::chrono::seconds(10)))throw std::runtime_error("channel not ready");return c;}
void set_deadline(grpc::ClientContext&c,std::uint64_t ms){c.set_deadline(std::chrono::system_clock::now()+std::chrono::milliseconds(ms));}
}  // namespace ECProject::WiseCode::RpcRepair
