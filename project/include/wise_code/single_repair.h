#pragma once

#include "wise_code/reference_decoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace ECProject::WiseCode::SingleRepair {

using HelperReader = std::function<GF16::Element(std::size_t, std::size_t)>;

struct BulkByteView {
    const std::uint8_t* data;
    std::size_t size;
};

enum class BulkRecoveryKernel {
    Scalar,
    Optimized,
    SimdShift,
    Simd,
};

const char* bulk_recovery_kernel_name(BulkRecoveryKernel kernel) noexcept;
BulkRecoveryKernel effective_bulk_recovery_kernel(BulkRecoveryKernel requested) noexcept;

struct BulkRecoveryOptions {
    BulkRecoveryKernel kernel = BulkRecoveryKernel::Simd;
    std::size_t workers = 16U;
};
using BulkHelperReader = std::function<BulkByteView(std::size_t, std::size_t)>;

struct HelperRead {
    std::size_t chunk;
    std::vector<std::size_t> subchunks;
};
struct RepairPlan {
    std::size_t lost_chunk;
    std::size_t s;
    std::size_t x;
    std::array<std::size_t, 4> selected_block_rows;
    std::vector<HelperRead> helpers;
    std::size_t total_elements;
    std::size_t total_bytes;
    double normalized_chunk_traffic;
};
struct RepairResult {
    ReferenceCodec::Chunk recovered;
    RepairPlan plan;
};
struct BulkWorkEstimate {
    std::size_t planned_inputs;
    std::size_t nonzero_recovery_coefficients;
    std::size_t gf_multiply_adds_per_symbol_lane;
};
struct ByteRepairResult {
    std::vector<std::uint8_t> recovered;
    RepairPlan plan;
};

class Repairer {
public:
    explicit Repairer(const std::string& artifact_path);
    RepairPlan plan(std::size_t lost) const;
    BulkWorkEstimate bulk_work_estimate(std::size_t lost) const;
    RepairResult repair(const ReferenceDecoder::PartialCodeword& partial,
                        std::size_t lost) const;
    RepairResult repair_with_reader(std::size_t lost, const HelperReader& reader) const;
    ReferenceCodec::Chunk recover_with_reader(std::size_t lost,
                                              const HelperReader& reader) const;
    std::vector<std::uint8_t> recover_bulk_bytes_with_reader(
        std::size_t lost, std::size_t symbols_per_subchunk,
        const BulkHelperReader& reader,
        BulkRecoveryOptions options = {}) const;
    std::vector<std::uint8_t> recover_bulk_bytes_scalar_with_reader(
        std::size_t lost, std::size_t symbols_per_subchunk,
        const BulkHelperReader& reader) const;
    ByteRepairResult repair_bytes(const ReferenceDecoder::PartialByteCodeword& partial,
                                  std::size_t lost) const;

private:
    RepairPlan build_plan(std::size_t lost) const;

    ParityCheck::NumericParityCheck parity_check_;
    struct BulkCoefficient {
        std::size_t chunk;
        std::size_t subchunk;
        std::array<GF16::Element, Structure::kAlpha> outputs;
    };
    struct OutputCoefficient {
        std::size_t input_index;
        GF16::Element coefficient;
    };
    using OutputCoefficients =
        std::array<std::vector<OutputCoefficient>, Structure::kAlpha>;

    std::vector<BulkCoefficient> build_bulk_coefficients(const RepairPlan& plan) const;
    static OutputCoefficients organize_bulk_coefficients(
        const std::vector<BulkCoefficient>& coefficients);

    std::array<RepairPlan, Structure::kN> plans_;
    std::array<std::vector<BulkCoefficient>, Structure::kN> bulk_coefficients_;
    std::array<OutputCoefficients, Structure::kN> output_coefficients_;
};

}  // namespace ECProject::WiseCode::SingleRepair
