#include "wise_code/coefficient_artifact.h"
#include "wise_code/structure.h"
#include <array>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>
namespace ECProject::WiseCode::CoefficientArtifact {
namespace {
constexpr std::array<std::uint32_t, 64> K{{
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2}};
std::uint32_t rotr(std::uint32_t x, unsigned n) { return (x >> n) | (x << (32U - n)); }
std::string quoted(const std::string& s) { return "\"" + s + "\""; }
std::string extract(const std::string& text, const std::string& prefix, const std::string& suffix,
                    std::size_t from = 0) {
    const auto begin = text.find(prefix, from);
    if (begin == std::string::npos) throw std::invalid_argument("missing artifact field: " + prefix);
    const auto value_begin = begin + prefix.size();
    const auto end = text.find(suffix, value_begin);
    if (end == std::string::npos) throw std::invalid_argument("malformed artifact field: " + prefix);
    return text.substr(value_begin, end - value_begin);
}
std::uint64_t unsigned_value(const std::string& value) {
    if (value.empty()) throw std::invalid_argument("empty unsigned value");
    std::size_t used = 0; const auto result = std::stoull(value, &used);
    if (used != value.size()) throw std::invalid_argument("invalid unsigned value");
    return result;
}
bool validation_matches(const CoefficientVerifier::ValidationSummary& lhs,
                        const CoefficientVerifier::ValidationSummary& rhs) {
    return lhs.checked == rhs.checked && lhs.group_checked == rhs.group_checked &&
           lhs.first_failing_quad == rhs.first_failing_quad &&
           lhs.validated == rhs.validated && lhs.complete == rhs.complete &&
           lhs.verification_scope == rhs.verification_scope &&
           lhs.machine_assurance == rhs.machine_assurance &&
           lhs.theorem_assurance == rhs.theorem_assurance;
}
}  // namespace
std::string sha256_hex(const std::string& input) {
    std::vector<std::uint8_t> data(input.begin(), input.end());
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    data.push_back(0x80); while (data.size() % 64 != 56) data.push_back(0);
    for (int i = 7; i >= 0; --i) data.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
    std::array<std::uint32_t, 8> h{{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                    0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19}};
    for (std::size_t offset = 0; offset < data.size(); offset += 64) {
        std::array<std::uint32_t, 64> w{};
        for (std::size_t i = 0; i < 16; ++i) w[i] =
            (std::uint32_t(data[offset+4*i])<<24)|(std::uint32_t(data[offset+4*i+1])<<16)|
            (std::uint32_t(data[offset+4*i+2])<<8)|data[offset+4*i+3];
        for (std::size_t i = 16; i < 64; ++i) {
            const auto s0=rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3);
            const auto s1=rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);
            w[i]=w[i-16]+s0+w[i-7]+s1;
        }
        auto a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (std::size_t i=0;i<64;++i) {
            const auto s1=rotr(e,6)^rotr(e,11)^rotr(e,25), ch=(e&f)^((~e)&g);
            const auto t1=hh+s1+ch+K[i]+w[i], s0=rotr(a,2)^rotr(a,13)^rotr(a,22);
            const auto maj=(a&b)^(a&c)^(b&c), t2=s0+maj;
            hh=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
    }
    std::ostringstream out; out << std::hex << std::setfill('0');
    for (auto x:h) out << std::setw(8) << x;
    return out.str();
}
std::string canonical_payload(const Artifact& a) {
    std::ostringstream out;
    out << "{\n  \"format\": \"wisecode-coefficients\",\n  \"version\": 1,\n"
        << "  \"n\": " << Structure::kN << ",\n  \"k\": " << Structure::kK
        << ",\n  \"m\": " << Structure::kM << ",\n  \"alpha\": " << Structure::kAlpha
        << ",\n  \"n_msr\": " << Structure::kNMsr << ",\n"
        << "  \"gf_polynomial\": \"0x1100B\",\n  \"serialization\": \"big-endian\",\n"
        << "  \"lambda_encoding\": \"uint16-uppercase-hex\",\n  \"lambdas\": [";
    for (std::size_t i=0;i<a.lambdas.size();++i) {
        if (i) out << ',';
        if (i % 16 == 0) out << "\n    ";
        out << '"' << std::uppercase << std::hex << std::setw(4) << std::setfill('0')
            << a.lambdas[i] << '"' << std::dec;
    }
    out << "\n  ],\n  \"seed\": " << a.seed << ",\n  \"attempts\": " << a.attempts
        << ",\n  \"verification_scope\": \"" << CoefficientVerifier::kVerificationScope << "\",\n";
#ifdef WISE_CODE_FAIR_106
    out << "  \"checked\": " << Structure::kN << ",\n"
        << "  \"profile\": \"fair-106\",\n"
        << "  \"distinct_lambdas\": " << a.lambdas.size() << ",\n"
        << "  \"theorem_assurance\": " << quoted(a.validation.theorem_assurance) << "\n}";
#else
    out << "  \"checked\": 465305,\n  \"group_sizes\": [52,48],\n"
        << "  \"group_combination_counts\": [270725,194580],\n"
        << "  \"theorem_assurance\": " << quoted(a.validation.theorem_assurance) << "\n}";
#endif
    return out.str();
}
std::string serialize(const Artifact& a) {
    const auto payload=canonical_payload(a); auto result=payload;
    result.pop_back(); result += ",\n  \"sha256\": \"" + sha256_hex(payload) + "\"\n}\n"; return result;
}
Artifact parse(const std::string& json) {
    const auto marker=std::string(",\n  \"sha256\": \""); const auto pos=json.rfind(marker);
    if (pos==std::string::npos || json.size()<pos+marker.size()+67) throw std::invalid_argument("missing checksum");
    const auto checksum=json.substr(pos+marker.size(),64);
    if (json.substr(pos+marker.size()+64)!="\"\n}\n") throw std::invalid_argument("non-canonical artifact ending");
    const auto payload=json.substr(0,pos)+"}";
    if (sha256_hex(payload)!=checksum) throw std::invalid_argument("artifact checksum mismatch");
    Artifact a;
    a.seed=unsigned_value(extract(payload,"  \"seed\": ",",\n"));
    a.attempts=unsigned_value(extract(payload,"  \"attempts\": ",",\n"));
    const auto list=extract(payload,"  \"lambdas\": [","\n  ],");
    std::size_t cursor=0,count=0;
    while ((cursor=list.find('"',cursor))!=std::string::npos) {
        const auto end=list.find('"',cursor+1); if(end==std::string::npos) throw std::invalid_argument("bad lambda");
        const auto token=list.substr(cursor+1,end-cursor-1);
        if(token.size()!=4 || count>=a.lambdas.size()) throw std::invalid_argument("bad lambda count or width");
        for(char ch:token) if(!std::isdigit(static_cast<unsigned char>(ch)) && !(ch>='A'&&ch<='F'))
            throw std::invalid_argument("lambda is not uppercase hex");
        a.lambdas[count++]=static_cast<GF16::Element>(std::stoul(token,nullptr,16)); cursor=end+1;
    }
    if(count!=a.lambdas.size()) throw std::invalid_argument("artifact lambda count does not match the configured profile");
#ifdef WISE_CODE_FAIR_106
    a.validation.checked=Structure::kN;
    a.validation.group_checked={Structure::kN,0U};
    a.validation.verification_scope=CoefficientVerifier::kVerificationScope;
    a.validation.machine_assurance="Distinct coefficients plus all single-chunk repair matrices validated by Repairer construction";
    a.validation.theorem_assurance="No four-erasure theorem assurance is asserted by this artifact";
#else
    a.validation.checked=CoefficientVerifier::kTotalCombinations;
    a.validation.group_checked={CoefficientVerifier::kGroup0Combinations,CoefficientVerifier::kGroup1Combinations};
#endif
    a.validation.complete=true;a.validation.validated=true;
    if (canonical_payload(a)!=payload) throw std::invalid_argument("artifact metadata or canonical form mismatch");
    if (!CoefficientVerifier::validate_distinct(a.lambdas)) throw std::invalid_argument("artifact lambdas are not distinct");
    return a;
}
Artifact load(const std::string& path) {
    std::ifstream in(path); if(!in) throw std::runtime_error("cannot open artifact: "+path);
    std::ostringstream text; text<<in.rdbuf(); return parse(text.str());
}
void require_fully_validated(const Artifact& artifact) {
    const auto& validation = artifact.validation;
    if (!validation.validated || !validation.complete ||
#ifdef WISE_CODE_FAIR_106
        validation.checked != Structure::kN || artifact.lambdas.size() != 1060U ||
#else
        validation.checked != CoefficientVerifier::kTotalCombinations ||
        validation.group_checked !=
            std::array<std::size_t, 2>{CoefficientVerifier::kGroup0Combinations,
                                       CoefficientVerifier::kGroup1Combinations} ||
#endif
        validation.verification_scope != CoefficientVerifier::kVerificationScope ||
        !CoefficientVerifier::validate_distinct(artifact.lambdas)) {
        throw std::invalid_argument("coefficient artifact is not fully validated");
    }
}
Artifact load_fully_validated(const std::string& path) {
    auto artifact = load(path);
    require_fully_validated(artifact);
    return artifact;
}
void write_verified(const std::string& path, const Artifact& a) {
    if(!a.validation.validated || !a.validation.complete)
        throw std::invalid_argument("refusing to write incompletely verified artifact");
    if(!CoefficientVerifier::validate_distinct(a.lambdas))
        throw std::invalid_argument("refusing to write artifact with duplicate lambdas");
    const auto verified=CoefficientVerifier::verify(a.lambdas);
    if(!verified.validated || !verified.complete)
        throw std::invalid_argument("refusing to write artifact that fails verification");
    if(!validation_matches(a.validation,verified))
        throw std::invalid_argument("artifact validation metadata does not match verification");
    Artifact verified_artifact=a;
    verified_artifact.validation=verified;
    std::ofstream out(path,std::ios::trunc); if(!out) throw std::runtime_error("cannot write artifact: "+path);
    out<<serialize(verified_artifact); if(!out) throw std::runtime_error("artifact write failed");
}
}  // namespace ECProject::WiseCode::CoefficientArtifact
