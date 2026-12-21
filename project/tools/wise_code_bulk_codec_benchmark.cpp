#include "wise_code/bulk_codec.h"
#include "wise_code/single_repair.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace W = ECProject::WiseCode;
namespace B = W::BulkCodec;
namespace S = W::SingleRepair;
using Clock = std::chrono::steady_clock;
volatile std::uint64_t benchmark_sink = 0U;

struct Options {
    std::string artifact = WISE_CODE_ARTIFACT_PATH;
    std::size_t chunk_bytes = 16U * 1024U * 1024U;
    std::size_t warmup = 1U;
    std::size_t iterations = 3U;
    std::size_t workers = 1U;
    std::size_t lost = 0U;
    std::string operation = "both";
    std::string output = "-";
};
struct Stats { double mean, median, p95, minimum, maximum; };

void help(std::ostream& out) {
    out << "Usage: wise_code_bulk_codec_benchmark [options]\n"
        << "  --artifact PATH          Coefficient artifact\n"
        << "  --chunk-bytes N          Bytes per chunk (default: 16777216)\n"
        << "  --operation encode|decode|both (default: both)\n"
        << "  --lost INDEX             Single lost chunk 0..99 (default: 0)\n"
        << "  --workers N              Compute workers (default: 1)\n"
        << "  --warmup N               Unmeasured iterations (default: 1)\n"
        << "  --iterations N           Measured iterations (default: 3)\n"
        << "  --output PATH|-          CSV destination (default: stdout)\n";
}
std::size_t number(const std::string& text, const std::string& option, bool zero) {
    if (text.empty() || text.front() == '-') throw std::invalid_argument(option + " requires an integer");
    std::size_t used=0; unsigned long long value=0;
    try { value=std::stoull(text,&used); } catch (...) { throw std::invalid_argument(option + " requires an integer"); }
    if (used!=text.size() || value>std::numeric_limits<std::size_t>::max() || (!zero && value==0))
        throw std::invalid_argument("invalid value for " + option);
    return static_cast<std::size_t>(value);
}
Options parse(int argc,char**argv) {
    Options o;
    for(int i=1;i<argc;++i){std::string a=argv[i]; if(a=="--help"){help(std::cout);std::exit(0);}
        if(++i>=argc)throw std::invalid_argument("missing value for "+a);std::string v=argv[i];
        if(a=="--artifact")o.artifact=v; else if(a=="--chunk-bytes")o.chunk_bytes=number(v,a,false);
        else if(a=="--warmup")o.warmup=number(v,a,true); else if(a=="--iterations")o.iterations=number(v,a,false);
        else if(a=="--workers")o.workers=number(v,a,false); else if(a=="--lost")o.lost=number(v,a,true);
        else if(a=="--operation")o.operation=v; else if(a=="--output")o.output=v; else throw std::invalid_argument("unknown option: "+a);
    }
    if(o.chunk_bytes%32U!=0U)throw std::invalid_argument("--chunk-bytes must be divisible by 32");
    if(o.lost>=W::Structure::kN)throw std::invalid_argument("--lost must be in 0..99");
    if(o.operation!="encode"&&o.operation!="decode"&&o.operation!="both")throw std::invalid_argument("invalid --operation");
    return o;
}
Stats stats(std::vector<double> x){std::sort(x.begin(),x.end());auto rank=[&](double p){return x[static_cast<std::size_t>(std::ceil(p*x.size()))-1U];};
    return{std::accumulate(x.begin(),x.end(),0.0)/x.size(),rank(.5),rank(.95),x.front(),x.back()};}
void fill(std::vector<std::vector<std::uint8_t>>& chunks){for(std::size_t c=0;c<chunks.size();++c)for(std::size_t i=0;i<chunks[c].size();++i)chunks[c][i]=static_cast<std::uint8_t>((c*131U+i*17U+(i>>8U))&255U);}

void row(std::ostream& out,const std::string& op,const Options&o,const std::vector<double>&seconds,
         std::size_t useful,std::size_t output,std::size_t actual_read,const std::string&scope){
    std::vector<double> us;for(double s:seconds)us.push_back(s*1e6);const auto st=stats(us);const double total=std::accumulate(seconds.begin(),seconds.end(),0.0);
    const double useful_rate=static_cast<double>(useful*seconds.size())/total/1048576.0;
    const double output_rate=static_cast<double>(output*seconds.size())/total/1048576.0;
    const double read_rate=static_cast<double>(actual_read*seconds.size())/total/1048576.0;
    out<<op<<','<<o.chunk_bytes<<','<<o.workers<<','<<o.warmup<<','<<o.iterations<<','<<o.lost<<','
       <<useful<<','<<output<<','<<actual_read<<','<<std::fixed<<std::setprecision(6)<<st.mean<<','<<st.median<<','<<st.p95<<','<<st.minimum<<','<<st.maximum<<','<<useful_rate<<','<<output_rate<<','<<read_rate<<','<<scope<<'\n';
}
int run(const Options&o){
    const bool do_encode=o.operation!="decode";
    const bool do_decode=o.operation!="encode";
    B::Encoder encoder(o.artifact); B::Workspace encode_workspace; S::Repairer repairer(o.artifact);
    std::vector<std::vector<std::uint8_t>> chunks(W::Structure::kN);
    for(auto& chunk:chunks)chunk.resize(o.chunk_bytes); fill(chunks);
    B::DataViews data{};B::ParityViews parity{};
    for(std::size_t i=0;i<data.size();++i)data[i]={chunks[i].data(),chunks[i].size()};
    for(std::size_t i=0;i<parity.size();++i)parity[i]={chunks[W::Structure::kK+i].data(),chunks[W::Structure::kK+i].size()};
    encoder.encode(data,parity,o.workers,&encode_workspace);
    const std::size_t sub=o.chunk_bytes/W::Structure::kAlpha;
    const std::size_t symbols=sub/W::GF16::kSerializedElementSize;
    const auto plan=repairer.plan(o.lost);
    const auto reader=[&](std::size_t chunk,std::size_t subchunk)->S::BulkByteView{return{chunks[chunk].data()+subchunk*sub,sub};};
    std::vector<std::uint8_t> recovered(o.chunk_bytes);
    repairer.recover_bulk_bytes_into_with_reader(o.lost,symbols,reader,recovered.data(),recovered.size(),{S::BulkRecoveryKernel::Simd,o.workers});
    if(recovered!=chunks[o.lost])throw std::runtime_error("bulk decode preflight mismatch");
    std::vector<double> enc,dec;
    for(std::size_t it=0;it<o.warmup+o.iterations;++it){
        if(do_encode){auto b=Clock::now();encoder.encode(data,parity,o.workers,&encode_workspace);auto e=Clock::now();if(it>=o.warmup)enc.push_back(std::chrono::duration<double>(e-b).count());}
        if(do_decode){auto b=Clock::now();repairer.recover_bulk_bytes_into_with_reader(o.lost,symbols,reader,recovered.data(),recovered.size(),{S::BulkRecoveryKernel::Simd,o.workers});auto e=Clock::now();if(it>=o.warmup)dec.push_back(std::chrono::duration<double>(e-b).count());}
        benchmark_sink^=chunks[96][it%o.chunk_bytes];benchmark_sink^=recovered[it%o.chunk_bytes];
    }
    if(recovered!=chunks[o.lost])throw std::runtime_error("bulk decode measured result mismatch");
    std::ofstream file;std::ostream*out=&std::cout;if(o.output!="-"){file.open(o.output);if(!file)throw std::runtime_error("cannot open output");out=&file;}
    *out<<"operation,chunk_bytes,workers,warmup,iterations,lost_chunk,useful_input_bytes_per_iteration,recovered_or_parity_bytes_per_iteration,actual_helper_read_bytes_per_iteration,mean_us,median_us,p95_us,min_us,max_us,useful_input_mib_per_second,output_mib_per_second,actual_read_mib_per_second,measured_scope\n";
    if(do_encode)row(*out,"encode",o,enc,W::Structure::kK*o.chunk_bytes,W::Structure::kM*o.chunk_bytes,0U,"96 data chunks to 4 parity chunks; allocation and setup excluded");
    if(do_decode)row(*out,"single_decode",o,dec,o.chunk_bytes,o.chunk_bytes,plan.total_elements*sub,"low-traffic single-chunk recovery compute; source I/O and setup excluded");
    std::cerr<<"Completed bulk benchmark; checksum="<<benchmark_sink<<'\n';return 0;
}
}
int main(int argc,char**argv){try{return run(parse(argc,argv));}catch(const std::exception&e){std::cerr<<"wise_code_bulk_codec_benchmark: "<<e.what()<<'\n';return 2;}}
