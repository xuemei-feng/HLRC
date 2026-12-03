#include "wise_code/coefficient_artifact.h"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <random>
#include <stdexcept>
using namespace ECProject::WiseCode;
namespace {
ParityCheck::LambdaParameters powers() { ParityCheck::LambdaParameters p{}; for(std::size_t i=0;i<p.size();++i)p[i]=GF16::pow(2,i+1); return p; }
template<class F> bool throws(F f){try{f();}catch(const std::exception&){return true;}return false;}
bool exists(const char* path){std::ifstream in(path);return in.good();}
}
int main(){
    namespace V=CoefficientVerifier;
    const auto& g0=V::group_chunks(0); const auto& g1=V::group_chunks(1);
    assert(g0.size()==52 && g1.size()==48 && g0[g0.size()-4]==96 && g0[g0.size()-3]==97 && g0[g0.size()-2]==98 && g0.back()==99);
    assert(g1[g1.size()-4]==92 && g1[g1.size()-3]==93 && g1[g1.size()-2]==94 && g1.back()==95);
    assert(V::kGroup0Combinations==270725 && V::kGroup1Combinations==194580 && V::kTotalCombinations==465305);
    std::mt19937 rng(7); for(int i=0;i<10000;++i){auto a=static_cast<GF16::Element>(rng()),b=static_cast<GF16::Element>(rng());assert(V::fast_multiply(a,b)==GF16::multiply(a,b));if(a)assert(V::fast_inverse(a)==GF16::inverse(a));}
    V::Matrix16 identity{};for(std::size_t i=0;i<16;++i)identity[i*16+i]=1;assert(V::rank16(identity)==16);identity[15*16+15]=0;assert(V::rank16(identity)==15);
    V::Matrix16 random_invertible{};for(std::size_t i=0;i<16;++i)for(std::size_t j=0;j<16;++j)random_invertible[i*16+j]=(j<i)?static_cast<GF16::Element>(rng()):((i==j)?1:0);assert(V::rank16(random_invertible)==16);
    V::Matrix64 identity64{};for(std::size_t i=0;i<64;++i)identity64[i*64+i]=1;assert(V::rank64(identity64)==64);identity64[63*64+63]=0;assert(V::rank64(identity64)==63);
    auto p=powers();assert(V::validate_distinct(p));auto duplicate=p;duplicate[1]=duplicate[0];assert(!V::validate_distinct(duplicate));
    ParityCheck::LambdaParameters with_zero{};for(std::size_t i=1;i<with_zero.size();++i)with_zero[i]=GF16::pow(2,i);assert(V::validate_distinct(with_zero));
    const V::Quad q{0,1,2,3};ParityCheck::NumericParityCheck check(p);
    assert(V::representative_matrix(p,q)==V::representative_matrix(check,q));
    const auto full=V::erased_matrix(check,q);const auto representative_rank=V::rank16(V::representative_matrix(p,q));const auto full_rank=V::rank64(full);assert(full_rank==4*representative_rank);assert((representative_rank==16)==(full_rank==64));
    for(std::size_t other=1;other<4;++other){V::Matrix16 extracted{};for(std::size_t r=0;r<16;++r)for(std::size_t b=0;b<4;++b)for(std::size_t t=0;t<4;++t)extracted[r*16+4*b+t]=full[(16*other+r)*64+16*b+4*other+t];assert(extracted==V::representative_matrix(p,q));}
    auto limited=V::verify(p,{17,false,{}});assert(limited.checked==17 && !limited.complete && !limited.validated && !limited.first_failing_quad);
    auto rejected=V::verify(duplicate);assert(rejected.checked==0 && !rejected.validated);
    auto complete=V::verify(p);assert(complete.validated && complete.complete && complete.checked==465305);assert(complete.group_checked[0]==270725 && complete.group_checked[1]==194580);
    CoefficientArtifact::Artifact a{p,1,1,complete};const auto text=CoefficientArtifact::serialize(a);auto loaded=CoefficientArtifact::parse(text);assert(loaded.lambdas==p);
    auto official=CoefficientArtifact::load(WISE_CODE_ARTIFACT_PATH);assert(official.validation.validated && official.lambdas==p);
    auto tampered=text;tampered[tampered.find("0002")+3]='3';assert(throws([&]{CoefficientArtifact::parse(tampered);}));
    const char* rejected_path="/tmp/wise_code_rejected_artifact.json";std::remove(rejected_path);
    auto incomplete=a;incomplete.validation.complete=false;assert(throws([&]{CoefficientArtifact::write_verified(rejected_path,incomplete);}));assert(!exists(rejected_path));
    auto forged_duplicate=a;forged_duplicate.lambdas=duplicate;assert(throws([&]{CoefficientArtifact::write_verified(rejected_path,forged_duplicate);}));assert(!exists(rejected_path));
    auto forged_failure=a;std::array<GF16::Element,65536> shuffled{};std::iota(shuffled.begin(),shuffled.end(),GF16::Element{0});std::mt19937 failure_rng(12345);std::shuffle(shuffled.begin(),shuffled.end(),failure_rng);std::copy_n(shuffled.begin(),forged_failure.lambdas.size(),forged_failure.lambdas.begin());
    assert(V::validate_distinct(forged_failure.lambdas));assert(throws([&]{CoefficientArtifact::write_verified(rejected_path,forged_failure);}));assert(!exists(rejected_path));
    std::remove(rejected_path);
}
