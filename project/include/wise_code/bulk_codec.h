#pragma once

#include "wise_code/reference_codec.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ECProject::WiseCode::BulkCodec {

struct ConstChunkView {
    const std::uint8_t* data;
    std::size_t size;
};

struct MutableChunkView {
    std::uint8_t* data;
    std::size_t size;
};

using DataViews = std::array<ConstChunkView, Structure::kK>;
using ParityViews = std::array<MutableChunkView, Structure::kM>;

struct Workspace {
    std::vector<std::uint8_t> rhs;
};

class Encoder {
public:
    explicit Encoder(const std::string& artifact_path);

    void encode(const DataViews& data, const ParityViews& parity,
                std::size_t workers = 1U, Workspace* workspace = nullptr) const;

private:
    ReferenceCodec::Encoder reference_;
    LinearAlgebra::Matrix data_matrix_;
};

}  // namespace ECProject::WiseCode::BulkCodec
