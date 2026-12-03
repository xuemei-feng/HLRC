#pragma once
#include "wise_code/coefficient_verifier.h"
#include <cstdint>
#include <string>
namespace ECProject::WiseCode::CoefficientArtifact {
struct Artifact {
    ParityCheck::LambdaParameters lambdas{};
    std::uint64_t seed = 0;
    std::size_t attempts = 0;
    CoefficientVerifier::ValidationSummary validation;
};
std::string sha256_hex(const std::string& input);
std::string canonical_payload(const Artifact& artifact);
std::string serialize(const Artifact& artifact);
Artifact parse(const std::string& json);
Artifact load(const std::string& path);
void require_fully_validated(const Artifact& artifact);
Artifact load_fully_validated(const std::string& path);
void write_verified(const std::string& path, const Artifact& artifact);
}  // namespace ECProject::WiseCode::CoefficientArtifact
