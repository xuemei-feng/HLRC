#include "wise_code/single_repair.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace ECProject::WiseCode::SingleRepair {
namespace {
constexpr std::size_t kChunkBytes = Structure::kAlpha * GF16::kSerializedElementSize;
void validate_partial(const ReferenceDecoder::PartialCodeword& partial, std::size_t lost) {
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    for (std::size_t chunk = 0; chunk < Structure::kN; ++chunk) {
        if (partial[chunk].has_value() == (chunk == lost)) {
            throw std::invalid_argument("single repair requires exactly the lost chunk absent");
        }
    }
}
}  // namespace

Repairer::Repairer(const std::string& artifact_path)
    : parity_check_(CoefficientArtifact::load_fully_validated(artifact_path).lambdas) {
    for (std::size_t lost = 0; lost < Structure::kN; ++lost) {
        plans_[lost] = build_plan(lost);
        bulk_coefficients_[lost] = build_bulk_coefficients(plans_[lost]);
    }
}

RepairPlan Repairer::build_plan(std::size_t lost) const {
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    const auto position = Structure::chunk_position(lost);
    RepairPlan result{lost, position.s, position.x, {}, {}, 0U, 0U, 0.0};
    std::size_t selected = 0U;
    std::set<std::size_t> selected_rows;
    for (std::size_t row = 0; row < Structure::kBlockRows; ++row) {
        if (Structure::digit(row, position.s) == position.x) {
            result.selected_block_rows[selected++] = row;
            selected_rows.insert(row);
        }
    }
    std::map<std::size_t, std::set<std::size_t>> reads;
    for (const auto& entry : parity_check_.entries()) {
        if (!selected_rows.count(entry.structural.sub_stripe_row) ||
            entry.structural.global_chunk == lost) continue;
        reads[entry.structural.global_chunk].insert(entry.structural.subchunk_column);
    }
    for (const auto& [chunk, subchunks] : reads) {
        result.helpers.push_back({chunk, {subchunks.begin(), subchunks.end()}});
        result.total_elements += subchunks.size();
    }
    if (result.helpers.size() != Structure::kN - 1U) {
        throw std::logic_error("single repair plan does not contain all 99 helpers");
    }
    result.total_bytes = result.total_elements * GF16::kSerializedElementSize;
    result.normalized_chunk_traffic =
        static_cast<double>(result.total_elements) / Structure::kAlpha;
    return result;
}


std::vector<Repairer::BulkCoefficient> Repairer::build_bulk_coefficients(
    const RepairPlan& repair_plan) const {
    LinearAlgebra::Matrix matrix(Structure::kAlpha, Structure::kAlpha);
    std::size_t equation = 0U;
    for (const auto block_row : repair_plan.selected_block_rows) {
        for (std::size_t component = 0; component < Structure::kM; ++component, ++equation) {
            const auto scalar_row = Structure::kM * block_row + component;
            for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
                matrix(equation, subchunk) = parity_check_.coefficient_at(
                    scalar_row, Structure::global_column(repair_plan.lost_chunk, subchunk));
            }
        }
    }
    const auto inverse = LinearAlgebra::invert(matrix);
    std::vector<BulkCoefficient> result;
    result.reserve(repair_plan.total_elements);
    for (const auto& helper : repair_plan.helpers) {
        for (const auto subchunk : helper.subchunks) {
            BulkCoefficient item{helper.chunk, subchunk, {}};
            for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
                GF16::Element value = GF16::kZero;
                equation = 0U;
                for (const auto block_row : repair_plan.selected_block_rows) {
                    for (std::size_t component = 0; component < Structure::kM;
                         ++component, ++equation) {
                        const auto scalar_row = Structure::kM * block_row + component;
                        const auto helper_coefficient = parity_check_.coefficient_at(
                            scalar_row, Structure::global_column(helper.chunk, subchunk));
                        value = GF16::add(value, GF16::multiply(
                            inverse(output, equation), helper_coefficient));
                    }
                }
                item.outputs[output] = value;
            }
            result.push_back(item);
        }
    }
    return result;
}

namespace {
struct FastFieldTables {
    std::array<std::uint16_t, 65536U> logarithm{};
    std::array<GF16::Element, 131070U> exponent{};

    FastFieldTables() {
        GF16::Element value = GF16::kOne;
        for (std::size_t index = 0; index < 65535U; ++index) {
            exponent[index] = value;
            exponent[index + 65535U] = value;
            logarithm[value] = static_cast<std::uint16_t>(index);
            value = GF16::multiply(value, GF16::kGenerator);
        }
        if (value != GF16::kOne) throw std::logic_error("GF16 generator table has wrong order");
    }

    GF16::Element multiply(GF16::Element lhs, GF16::Element rhs) const noexcept {
        if (lhs == GF16::kZero || rhs == GF16::kZero) return GF16::kZero;
        return exponent[static_cast<std::size_t>(logarithm[lhs]) + logarithm[rhs]];
    }
};

const FastFieldTables& fast_field_tables() {
    static const FastFieldTables tables;
    return tables;
}
}  // namespace

std::vector<std::uint8_t> Repairer::recover_bulk_bytes_with_reader(
    std::size_t lost, std::size_t symbols_per_subchunk,
    const BulkHelperReader& reader) const {
    if (!reader) throw std::invalid_argument("bulk helper reader must not be empty");
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    if (symbols_per_subchunk == 0U) {
        throw std::invalid_argument("symbols per subchunk must be greater than zero");
    }
    constexpr auto maximum = std::numeric_limits<std::size_t>::max();
    if (symbols_per_subchunk > maximum / GF16::kSerializedElementSize) {
        throw std::invalid_argument("bulk subchunk byte size overflows size_t");
    }
    const std::size_t subchunk_bytes = symbols_per_subchunk * GF16::kSerializedElementSize;
    if (subchunk_bytes > maximum / Structure::kAlpha) {
        throw std::invalid_argument("bulk recovered byte size overflows size_t");
    }
    std::vector<std::uint8_t> recovered(
        Structure::kAlpha * subchunk_bytes, static_cast<std::uint8_t>(0U));
    const auto& tables = fast_field_tables();
    for (const auto& item : bulk_coefficients_[lost]) {
        const auto input = reader(item.chunk, item.subchunk);
        if (input.data == nullptr || input.size != subchunk_bytes) {
            throw std::invalid_argument("bulk helper reader returned an invalid byte view");
        }
        for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
            const auto coefficient = item.outputs[output];
            if (coefficient == GF16::kZero) continue;
            auto* destination = recovered.data() + output * subchunk_bytes;
            for (std::size_t offset = 0; offset < subchunk_bytes; offset += 2U) {
                const auto input_value = static_cast<GF16::Element>(
                    (static_cast<GF16::Element>(input.data[offset]) << 8U) |
                    static_cast<GF16::Element>(input.data[offset + 1U]));
                const auto current = static_cast<GF16::Element>(
                    (static_cast<GF16::Element>(destination[offset]) << 8U) |
                    static_cast<GF16::Element>(destination[offset + 1U]));
                const auto value = GF16::add(current, tables.multiply(coefficient, input_value));
                destination[offset] = static_cast<std::uint8_t>(value >> 8U);
                destination[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
            }
        }
    }
    return recovered;
}

RepairPlan Repairer::plan(std::size_t lost) const {
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    return plans_[lost];
}

BulkWorkEstimate Repairer::bulk_work_estimate(std::size_t lost) const {
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    std::size_t nonzero = 0U;
    for (const auto& item : bulk_coefficients_[lost]) {
        nonzero += static_cast<std::size_t>(std::count_if(
            item.outputs.begin(), item.outputs.end(),
            [](GF16::Element coefficient) { return coefficient != GF16::kZero; }));
    }
    return {plans_[lost].total_elements, nonzero, nonzero};
}

ReferenceCodec::Chunk Repairer::recover_with_reader(
    std::size_t lost, const HelperReader& reader) const {
    if (!reader) throw std::invalid_argument("helper reader must not be empty");
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    const auto& repair_plan = plans_[lost];
    std::map<std::pair<std::size_t, std::size_t>, GF16::Element> gathered;
    for (const auto& helper : repair_plan.helpers) {
        for (const auto subchunk : helper.subchunks) {
            const auto key = std::make_pair(helper.chunk, subchunk);
            if (!gathered.emplace(key, reader(helper.chunk, subchunk)).second) {
                throw std::logic_error("single repair plan contains a duplicate helper read");
            }
        }
    }
    if (gathered.size() != repair_plan.total_elements) {
        throw std::logic_error("single repair gathered element count does not match plan");
    }

    LinearAlgebra::Matrix matrix(Structure::kAlpha, Structure::kAlpha);
    std::vector<GF16::Element> rhs(Structure::kAlpha, GF16::kZero);
    std::set<std::pair<std::size_t, std::size_t>> required;
    std::size_t equation = 0U;
    for (const auto block_row : repair_plan.selected_block_rows) {
        for (std::size_t component = 0; component < Structure::kM; ++component, ++equation) {
            const auto scalar_row = Structure::kM * block_row + component;
            for (std::size_t subchunk = 0; subchunk < Structure::kAlpha; ++subchunk) {
                matrix(equation, subchunk) = parity_check_.coefficient_at(
                    scalar_row, Structure::global_column(lost, subchunk));
            }
            for (const auto& [key, value] : gathered) {
                const auto coefficient = parity_check_.coefficient_at(
                    scalar_row, Structure::global_column(key.first, key.second));
                if (coefficient == GF16::kZero) continue;
                required.insert(key);
                rhs[equation] = GF16::add(
                    rhs[equation], GF16::multiply(coefficient, value));
            }
        }
    }
    if (required.size() != gathered.size()) {
        throw std::logic_error("single repair plan does not exactly match equation reads");
    }
    const auto solution = LinearAlgebra::solve_unique(matrix, rhs);
    ReferenceCodec::Chunk recovered{};
    std::copy(solution.begin(), solution.end(), recovered.begin());
    return recovered;
}

RepairResult Repairer::repair_with_reader(std::size_t lost, const HelperReader& reader) const {
    auto recovered = recover_with_reader(lost, reader);
    return {std::move(recovered), plan(lost)};
}

RepairResult Repairer::repair(const ReferenceDecoder::PartialCodeword& partial,
                              std::size_t lost) const {
    validate_partial(partial, lost);
    return repair_with_reader(lost, [&](std::size_t chunk, std::size_t subchunk) {
        return partial[chunk]->at(subchunk);
    });
}

ByteRepairResult Repairer::repair_bytes(
    const ReferenceDecoder::PartialByteCodeword& partial, std::size_t lost) const {
    ReferenceDecoder::PartialCodeword elements{};
    for (std::size_t chunk = 0; chunk < Structure::kN; ++chunk) {
        if (!partial[chunk]) continue;
        if (partial[chunk]->size() != kChunkBytes) {
            throw std::invalid_argument("each repair byte chunk must be exactly 32 bytes");
        }
        const auto decoded = GF16::deserialize_big_endian(*partial[chunk]);
        ReferenceCodec::Chunk value{};
        std::copy(decoded.begin(), decoded.end(), value.begin());
        elements[chunk] = value;
    }
    const auto repaired = repair(elements, lost);
    return {GF16::serialize_big_endian(std::vector<GF16::Element>(
                repaired.recovered.begin(), repaired.recovered.end())), repaired.plan};
}

}  // namespace ECProject::WiseCode::SingleRepair
