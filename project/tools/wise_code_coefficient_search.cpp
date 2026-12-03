#include "wise_code/coefficient_artifact.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
using namespace ECProject::WiseCode;
namespace {
struct Options { std::uint64_t seed=1; std::size_t max_candidates=1; std::string output; };
Options parse(int argc,char** argv) {
    Options o;
    for(int i=1;i<argc;++i) {
        const std::string a=argv[i];
        auto value=[&] { if(++i>=argc) throw std::invalid_argument("missing value for "+a); return std::string(argv[i]); };
        if(a=="--seed") o.seed=std::stoull(value());
        else if(a=="--max-candidates") o.max_candidates=std::stoull(value());
        else if(a=="--output") o.output=value();
        else throw std::invalid_argument("unknown option: "+a);
    }
    if (o.output.empty()) throw std::invalid_argument("--output is required");
    return o;
}
ParityCheck::LambdaParameters candidate(std::uint64_t seed,std::size_t attempt) {
    std::array<std::uint32_t,65535> exponents{};
    std::iota(exponents.begin(),exponents.end(),0U);
    if(attempt!=0) { std::mt19937_64 rng(seed+attempt); std::shuffle(exponents.begin(),exponents.end(),rng); }
    const std::size_t offset=static_cast<std::size_t>(seed%65535U);
    ParityCheck::LambdaParameters p{};
    for(std::size_t i=0;i<p.size();++i) p[i]=GF16::pow(GF16::kGenerator,(exponents[i]+offset)%65535U);
    return p;
}
}
int main(int argc,char** argv) {
    try {
        const auto o=parse(argc,argv);
        const auto start=std::chrono::steady_clock::now();
        for(std::size_t attempt=0;attempt<o.max_candidates;++attempt) {
            auto p=candidate(o.seed,attempt);
            if(!CoefficientVerifier::validate_distinct(p)) continue;
            auto summary=CoefficientVerifier::verify(p);
            if(summary.validated) {
                CoefficientArtifact::Artifact artifact{p,o.seed,attempt+1,summary};
                CoefficientArtifact::write_verified(o.output,artifact);
                const auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
                std::cout<<"VERIFIED COEFFICIENTS seed="<<o.seed<<" attempts="<<attempt+1
                         <<" checked="<<summary.checked<<" seconds="<<elapsed<<"\n"; return 0;
            }
        }
        std::cerr<<"没有已验证系数 / NO VERIFIED COEFFICIENTS seed="<<o.seed
                 <<" attempts="<<o.max_candidates<<"\n"; return 2;
    } catch(const std::exception& e) {
        std::cerr<<"error: "<<e.what()<<"\n没有已验证系数 / NO VERIFIED COEFFICIENTS\n"; return 1;
    }
}
