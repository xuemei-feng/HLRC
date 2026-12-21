#include "wise_code/single_repair.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <thread>

#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define WISE_CODE_HAS_AVX2_TARGET 1
#else
#define WISE_CODE_HAS_AVX2_TARGET 0
#endif

namespace ECProject::WiseCode::SingleRepair {
namespace {
constexpr std::size_t kChunkBytes = Structure::kAlpha * GF16::kSerializedElementSize;
void initialize_simd_tables();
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
    initialize_simd_tables();
    for (std::size_t lost = 0; lost < Structure::kN; ++lost) {
        plans_[lost] = build_plan(lost);
        bulk_coefficients_[lost] = build_bulk_coefficients(plans_[lost]);
        output_coefficients_[lost] = organize_bulk_coefficients(bulk_coefficients_[lost]);
#if WISE_CODE_HAS_AVX2_TARGET
        if constexpr (Structure::kAlpha == 16U) {
            fused_plans_[lost][0] = build_fused_plan(lost, 4U);
            fused_plans_[lost][1] = build_fused_plan(lost, 8U);
        }
#endif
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
        throw std::logic_error("single repair plan does not contain all required helpers");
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

Repairer::OutputCoefficients Repairer::organize_bulk_coefficients(
    const std::vector<BulkCoefficient>& coefficients) {
    OutputCoefficients result;
    for (std::size_t input = 0; input < coefficients.size(); ++input) {
        for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
            const auto coefficient = coefficients[input].outputs[output];
            if (coefficient != GF16::kZero) {
                result[output].push_back({input, coefficient});
            }
        }
    }
    return result;
}

Repairer::FusedPlan Repairer::build_fused_plan(std::size_t lost, std::size_t width) const {
    FusedPlan plan(Structure::kAlpha / width);
    const auto& coefficients = bulk_coefficients_[lost];
    for (std::size_t group = 0; group < plan.size(); ++group) {
        auto& entry = plan[group];
        for (std::size_t slot = 0; slot < width; ++slot) {
            const auto index = group * width + slot;
            // Put outputs differing in the repaired digit in the same group.
            entry.outputs[slot] = plans_[lost].s == 0U ? index :
                (index % Structure::kM) * Structure::kM + index / Structure::kM;
        }
        for (std::size_t input = 0; input < coefficients.size(); ++input) {
            FusedInput term{input};
            bool used = false;
            for (std::size_t slot = 0; slot < width; ++slot) {
                term.coefficients[slot] = coefficients[input].outputs[entry.outputs[slot]];
                used |= term.coefficients[slot] != GF16::kZero;
            }
            if (used) entry.inputs.push_back(term);
        }
    }
    return plan;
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

struct alignas(16) NibbleLookup {
    std::array<std::uint8_t, 16U> low{};
    std::array<std::uint8_t, 16U> high{};
};

using CoefficientLookup = std::array<NibbleLookup, 4U>;

const std::array<CoefficientLookup, 65536U>& nibble_tables() {
    static const auto tables = [] {
        std::array<CoefficientLookup, 65536U> result{};
        for (std::size_t coefficient = 0; coefficient < result.size(); ++coefficient) {
            for (std::size_t position = 0; position < 4U; ++position) {
                for (std::size_t nibble = 0; nibble < 16U; ++nibble) {
                    const auto basis = static_cast<GF16::Element>(nibble << (4U * position));
                    const auto value = GF16::multiply(
                        static_cast<GF16::Element>(coefficient), basis);
                    result[coefficient][position].low[nibble] =
                        static_cast<std::uint8_t>(value & 0xFFU);
                    result[coefficient][position].high[nibble] =
                        static_cast<std::uint8_t>(value >> 8U);
                }
            }
        }
        return result;
    }();
    return tables;
}

void initialize_simd_tables() {
    (void)nibble_tables();
}

#if WISE_CODE_HAS_AVX2_TARGET
__attribute__((target("avx2")))
void accumulate_avx2(const std::uint8_t* source, std::uint8_t* destination,
                     std::size_t bytes, GF16::Element coefficient) noexcept {
    const __m256i swap_bytes = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    const __m256i zero = _mm256_setzero_si256();
    const __m256i reduction = _mm256_set1_epi16(0x100B);
    std::size_t offset = 0U;
    for (; offset + 128U <= bytes; offset += 128U) {
        __m256i x0 = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset)), swap_bytes);
        __m256i x1 = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset + 32U)), swap_bytes);
        __m256i x2 = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset + 64U)), swap_bytes);
        __m256i x3 = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset + 96U)), swap_bytes);
        __m256i p0 = zero;
        __m256i p1 = zero;
        __m256i p2 = zero;
        __m256i p3 = zero;
        unsigned bits = coefficient;
        while (bits != 0U) {
            if ((bits & 1U) != 0U) {
                p0 = _mm256_xor_si256(p0, x0);
                p1 = _mm256_xor_si256(p1, x1);
                p2 = _mm256_xor_si256(p2, x2);
                p3 = _mm256_xor_si256(p3, x3);
            }
            bits >>= 1U;
            if (bits == 0U) break;
            const __m256i c0 = _mm256_cmpgt_epi16(zero, x0);
            const __m256i c1 = _mm256_cmpgt_epi16(zero, x1);
            const __m256i c2 = _mm256_cmpgt_epi16(zero, x2);
            const __m256i c3 = _mm256_cmpgt_epi16(zero, x3);
            x0 = _mm256_xor_si256(_mm256_slli_epi16(x0, 1), _mm256_and_si256(c0, reduction));
            x1 = _mm256_xor_si256(_mm256_slli_epi16(x1, 1), _mm256_and_si256(c1, reduction));
            x2 = _mm256_xor_si256(_mm256_slli_epi16(x2, 1), _mm256_and_si256(c2, reduction));
            x3 = _mm256_xor_si256(_mm256_slli_epi16(x3, 1), _mm256_and_si256(c3, reduction));
        }
        p0 = _mm256_xor_si256(p0, _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset)));
        p1 = _mm256_xor_si256(p1, _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset + 32U)));
        p2 = _mm256_xor_si256(p2, _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset + 64U)));
        p3 = _mm256_xor_si256(p3, _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset + 96U)));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset), p0);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset + 32U), p1);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset + 64U), p2);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset + 96U), p3);
    }
    for (; offset + 32U <= bytes; offset += 32U) {
        __m256i value = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset)), swap_bytes);
        __m256i product = zero;
        unsigned bits = coefficient;
        while (bits != 0U) {
            if ((bits & 1U) != 0U) product = _mm256_xor_si256(product, value);
            bits >>= 1U;
            if (bits == 0U) break;
            const __m256i carry = _mm256_cmpgt_epi16(zero, value);
            value = _mm256_xor_si256(
                _mm256_slli_epi16(value, 1), _mm256_and_si256(carry, reduction));
        }
        const __m256i current = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                            _mm256_xor_si256(current, product));
    }
    for (; offset < bytes; offset += 2U) {
        const auto input = static_cast<GF16::Element>(
            (static_cast<GF16::Element>(source[offset]) << 8U) | source[offset + 1U]);
        GF16::Element current;
        std::memcpy(&current, destination + offset, sizeof(current));
        current = GF16::add(current, GF16::multiply(coefficient, input));
        std::memcpy(destination + offset, &current, sizeof(current));
    }
}

__attribute__((target("avx2")))
__m256i multiply_nibbles_16(__m256i value, const CoefficientLookup& lookup) noexcept {
    const __m256i zero = _mm256_setzero_si256();
    const __m256i mask = _mm256_set1_epi16(0x000F);
    __m256i product = zero;
    for (int position = 0; position < 4; ++position) {
        const __m256i indices16 = _mm256_and_si256(
            _mm256_srli_epi16(value, 4 * position), mask);
        const __m256i indices8 = _mm256_packus_epi16(indices16, zero);
        const __m128i low128 = _mm_load_si128(
            reinterpret_cast<const __m128i*>(lookup[position].low.data()));
        const __m128i high128 = _mm_load_si128(
            reinterpret_cast<const __m128i*>(lookup[position].high.data()));
        const __m256i low_table = _mm256_broadcastsi128_si256(low128);
        const __m256i high_table = _mm256_broadcastsi128_si256(high128);
        const __m256i low = _mm256_shuffle_epi8(low_table, indices8);
        const __m256i high = _mm256_shuffle_epi8(high_table, indices8);
        product = _mm256_xor_si256(product, _mm256_unpacklo_epi8(low, high));
    }
    return product;
}

__attribute__((target("avx2")))
void accumulate_table_avx2(const std::uint8_t* source, std::uint8_t* destination,
                           std::size_t bytes, GF16::Element coefficient,
                           const CoefficientLookup& lookup) noexcept {
    const __m256i swap_bytes = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    std::size_t offset = 0U;
    if (coefficient == GF16::kOne) {
        for (; offset + 32U <= bytes; offset += 32U) {
            const __m256i value = _mm256_shuffle_epi8(_mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(source + offset)), swap_bytes);
            const __m256i current = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(destination + offset));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                                _mm256_xor_si256(current, value));
        }
    } else {
        for (; offset + 32U <= bytes; offset += 32U) {
            const __m256i value = _mm256_shuffle_epi8(_mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(source + offset)), swap_bytes);
            const __m256i product = multiply_nibbles_16(value, lookup);
            const __m256i current = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(destination + offset));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                                _mm256_xor_si256(current, product));
        }
    }
    for (; offset < bytes; offset += 2U) {
        const auto input = static_cast<GF16::Element>(
            (static_cast<GF16::Element>(source[offset]) << 8U) | source[offset + 1U]);
        GF16::Element current;
        std::memcpy(&current, destination + offset, sizeof(current));
        current = GF16::add(current, GF16::multiply(coefficient, input));
        std::memcpy(destination + offset, &current, sizeof(current));
    }
}

__attribute__((target("avx2")))
void native_to_big_endian_avx2(std::uint8_t* destination, std::size_t bytes) noexcept {
    const __m256i swap_bytes = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    std::size_t offset = 0U;
    for (; offset + 32U <= bytes; offset += 32U) {
        const __m256i value = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(destination + offset));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(destination + offset),
                            _mm256_shuffle_epi8(value, swap_bytes));
    }
    for (; offset < bytes; offset += 2U) {
        GF16::Element value;
        std::memcpy(&value, destination + offset, sizeof(value));
        destination[offset] = static_cast<std::uint8_t>(value >> 8U);
        destination[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
    }
}
struct FusedTerm {
    std::uint8_t* destination;
    const CoefficientLookup* lookup;
    GF16::Element coefficient;
};

__attribute__((target("avx2"), always_inline))
inline __m256i multiply_prepared_avx2(const __m256i (&indices)[4],
                                    const CoefficientLookup& lookup) noexcept {
    auto product = _mm256_setzero_si256();
    for (int p = 0; p < 4; ++p) {
        const auto lo = _mm256_broadcastsi128_si256(_mm_load_si128(
            reinterpret_cast<const __m128i*>(lookup[p].low.data())));
        const auto hi = _mm256_broadcastsi128_si256(_mm_load_si128(
            reinterpret_cast<const __m128i*>(lookup[p].high.data())));
        product = _mm256_xor_si256(product, _mm256_unpacklo_epi8(
            _mm256_shuffle_epi8(lo, indices[p]), _mm256_shuffle_epi8(hi, indices[p])));
    }
    return product;
}

__attribute__((target("avx2")))
void accumulate_fused_avx2(const std::uint8_t* source, std::size_t bytes,
                          const FusedTerm* terms, std::size_t count) noexcept {
    if (count == 1U) {
        accumulate_table_avx2(source, terms[0].destination, bytes,
                              terms[0].coefficient, *terms[0].lookup);
        return;
    }
    const auto swap = _mm256_setr_epi8(
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14,
        1, 0, 3, 2, 5, 4, 7, 6, 9, 8, 11, 10, 13, 12, 15, 14);
    const auto zero = _mm256_setzero_si256();
    const auto mask = _mm256_set1_epi16(15);
    std::size_t offset = 0;
    for (; offset + 32U <= bytes; offset += 32U) {
        const auto value = _mm256_shuffle_epi8(_mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(source + offset)), swap);
        const __m256i indices[4] = {
            _mm256_packus_epi16(_mm256_and_si256(value, mask), zero),
            _mm256_packus_epi16(_mm256_and_si256(_mm256_srli_epi16(value, 4), mask), zero),
            _mm256_packus_epi16(_mm256_and_si256(_mm256_srli_epi16(value, 8), mask), zero),
            _mm256_packus_epi16(_mm256_srli_epi16(value, 12), zero)};
        for (std::size_t i = 0; i < count; ++i) {
            auto* dest = reinterpret_cast<__m256i*>(terms[i].destination + offset);
            const auto product = terms[i].coefficient == GF16::kOne ? value :
                multiply_prepared_avx2(indices, *terms[i].lookup);
            _mm256_storeu_si256(dest, _mm256_xor_si256(_mm256_loadu_si256(dest), product));
        }
    }
    if (offset != bytes) {
        for (std::size_t i = 0; i < count; ++i) {
            accumulate_table_avx2(source + offset, terms[i].destination + offset,
                                  bytes - offset, terms[i].coefficient, *terms[i].lookup);
        }
    }
}
#endif
}  // namespace

const char* bulk_recovery_kernel_name(BulkRecoveryKernel kernel) noexcept {
    switch (kernel) {
        case BulkRecoveryKernel::Scalar: return "scalar";
        case BulkRecoveryKernel::Optimized: return "optimized";
        case BulkRecoveryKernel::SimdShift: return "simd-shift";
        case BulkRecoveryKernel::Simd: return "simd";
        case BulkRecoveryKernel::SimdFused4: return "simd-fused4";
        case BulkRecoveryKernel::SimdFused8: return "simd-fused8";
    }
    return "unknown";
}

BulkRecoveryKernel effective_bulk_recovery_kernel(BulkRecoveryKernel requested) noexcept {
    if (requested != BulkRecoveryKernel::Simd &&
        requested != BulkRecoveryKernel::SimdShift &&
        requested != BulkRecoveryKernel::SimdFused4 &&
        requested != BulkRecoveryKernel::SimdFused8) return requested;
#if WISE_CODE_HAS_AVX2_TARGET
    if (Structure::kAlpha != 16U && (requested == BulkRecoveryKernel::SimdFused4 ||
                                    requested == BulkRecoveryKernel::SimdFused8)) {
        requested = BulkRecoveryKernel::Simd;
    }
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") ? requested : BulkRecoveryKernel::Optimized;
#else
    return BulkRecoveryKernel::Optimized;
#endif
}

std::vector<std::uint8_t> Repairer::recover_bulk_bytes_with_reader(
    std::size_t lost, std::size_t symbols_per_subchunk,
    const BulkHelperReader& reader, BulkRecoveryOptions options) const {
    if (!reader) throw std::invalid_argument("bulk helper reader must not be empty");
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    if (symbols_per_subchunk == 0U) {
        throw std::invalid_argument("symbols per subchunk must be greater than zero");
    }
    if (options.workers == 0U) {
        throw std::invalid_argument("bulk recovery workers must be greater than zero");
    }
    constexpr auto maximum = std::numeric_limits<std::size_t>::max();
    if (symbols_per_subchunk > maximum / GF16::kSerializedElementSize) {
        throw std::invalid_argument("bulk subchunk byte size overflows size_t");
    }
    const std::size_t subchunk_bytes = symbols_per_subchunk * GF16::kSerializedElementSize;
    if (subchunk_bytes > maximum / Structure::kAlpha) {
        throw std::invalid_argument("bulk recovered byte size overflows size_t");
    }

    const auto& coefficients = bulk_coefficients_[lost];
    std::vector<BulkByteView> inputs;
    inputs.reserve(coefficients.size());
    for (const auto& item : coefficients) {
        const auto input = reader(item.chunk, item.subchunk);
        if (input.data == nullptr || input.size != subchunk_bytes) {
            throw std::invalid_argument("bulk helper reader returned an invalid byte view");
        }
        inputs.push_back(input);
    }

    std::vector<std::uint8_t> recovered(
        Structure::kAlpha * subchunk_bytes, static_cast<std::uint8_t>(0U));
    const auto& tables = fast_field_tables();
    const auto accumulate = [&](std::size_t output, std::size_t input_index,
                                GF16::Element coefficient) {
        const auto* source = inputs[input_index].data;
        auto* destination = recovered.data() + output * subchunk_bytes;
        for (std::size_t offset = 0; offset < subchunk_bytes; offset += 2U) {
            const auto input_value = static_cast<GF16::Element>(
                (static_cast<GF16::Element>(source[offset]) << 8U) |
                static_cast<GF16::Element>(source[offset + 1U]));
            const auto current = static_cast<GF16::Element>(
                (static_cast<GF16::Element>(destination[offset]) << 8U) |
                static_cast<GF16::Element>(destination[offset + 1U]));
            const auto value = GF16::add(current, tables.multiply(coefficient, input_value));
            destination[offset] = static_cast<std::uint8_t>(value >> 8U);
            destination[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
        }
    };

    const auto effective_kernel = effective_bulk_recovery_kernel(options.kernel);
    if (effective_kernel == BulkRecoveryKernel::Scalar) {
        for (std::size_t input = 0; input < coefficients.size(); ++input) {
            for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
                const auto coefficient = coefficients[input].outputs[output];
                if (coefficient != GF16::kZero) accumulate(output, input, coefficient);
            }
        }
        return recovered;
    }

    const auto recover_output = [&](std::size_t output) {
        if (effective_kernel == BulkRecoveryKernel::SimdShift ||
            effective_kernel == BulkRecoveryKernel::Simd) {
#if WISE_CODE_HAS_AVX2_TARGET
            auto* destination = recovered.data() + output * subchunk_bytes;
            if (effective_kernel == BulkRecoveryKernel::SimdShift) {
                for (const auto& item : output_coefficients_[lost][output]) {
                    accumulate_avx2(inputs[item.input_index].data, destination,
                                    subchunk_bytes, item.coefficient);
                }
            } else {
                constexpr std::size_t kTileBytes = 256U * 1024U;
                const auto& tables = nibble_tables();
                for (std::size_t tile = 0U; tile < subchunk_bytes; tile += kTileBytes) {
                    const std::size_t bytes = std::min(kTileBytes, subchunk_bytes - tile);
                    for (const auto& item : output_coefficients_[lost][output]) {
                        accumulate_table_avx2(inputs[item.input_index].data + tile,
                                              destination + tile, bytes, item.coefficient,
                                              tables[item.coefficient]);
                    }
                }
            }
            native_to_big_endian_avx2(destination, subchunk_bytes);
#endif
            return;
        }
        for (const auto& item : output_coefficients_[lost][output]) {
            accumulate(output, item.input_index, item.coefficient);
        }
    };
    constexpr std::size_t kParallelThresholdBytes = 64U * 1024U;
    std::size_t tasks = Structure::kAlpha;
#if WISE_CODE_HAS_AVX2_TARGET
    const bool fused = effective_kernel == BulkRecoveryKernel::SimdFused4 ||
                       effective_kernel == BulkRecoveryKernel::SimdFused8;
    const std::size_t width = effective_kernel == BulkRecoveryKernel::SimdFused8 ? 8U : 4U;
    const auto& fused_plan = fused_plans_[lost][width == 8U ? 1U : 0U];
    const auto groups = fused_plan.size();
    constexpr std::size_t kFusedTileBytes = 64U * 1024U;
    const auto tiles = 1U + (subchunk_bytes - 1U) / kFusedTileBytes;
    if (fused) tasks = groups * tiles;
#endif
    const auto recover_task = [&](std::size_t task) {
#if WISE_CODE_HAS_AVX2_TARGET
        if (fused) {
            // Each task owns a disjoint output group and byte range.
            const auto group = task % groups;
            const auto tile = task / groups * kFusedTileBytes;
            const auto bytes = std::min(kFusedTileBytes, subchunk_bytes - tile);
            const auto& tables = nibble_tables();
            std::array<std::uint8_t*, 8> destinations{};
            const auto& entry = fused_plan[group];
            for (std::size_t i = 0; i < width; ++i) {
                destinations[i] = recovered.data() + entry.outputs[i] * subchunk_bytes + tile;
            }
            for (const auto& input : entry.inputs) {
                std::array<FusedTerm, 8> terms;
                std::size_t count = 0;
                for (std::size_t i = 0; i < width; ++i) {
                    const auto coefficient = input.coefficients[i];
                    if (coefficient != GF16::kZero) {
                        terms[count++] = {destinations[i], &tables[coefficient], coefficient};
                    }
                }
                accumulate_fused_avx2(inputs[input.input_index].data + tile, bytes, terms.data(), count);
            }
            for (std::size_t i = 0; i < width; ++i) {
                native_to_big_endian_avx2(destinations[i], bytes);
            }
            return;
        }
#endif
        recover_output(task);
    };
    const std::size_t worker_count = subchunk_bytes < kParallelThresholdBytes
        ? 1U : std::min({options.workers, tasks,
                         std::max<std::size_t>(1U, std::thread::hardware_concurrency())});
    if (worker_count == 1U) {
        for (std::size_t task = 0; task < tasks; ++task) recover_task(task);
        return recovered;
    }

    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    try {
        for (std::size_t worker = 0; worker < worker_count; ++worker) {
            workers.emplace_back([&, worker] {
                for (std::size_t task = worker; task < tasks; task += worker_count) {
                    recover_task(task);
                }
            });
        }
    } catch (...) {
        for (auto& worker : workers) worker.join();
        throw;
    }
    for (auto& worker : workers) worker.join();
    return recovered;
}

std::vector<std::uint8_t> Repairer::recover_bulk_bytes_scalar_with_reader(
    std::size_t lost, std::size_t symbols_per_subchunk,
    const BulkHelperReader& reader) const {
    return recover_bulk_bytes_with_reader(
        lost, symbols_per_subchunk, reader,
        {BulkRecoveryKernel::Scalar, 1U});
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

const std::vector<PipelineInput>& Repairer::pipeline_inputs(std::size_t lost) const {
    if (lost >= Structure::kN) throw std::invalid_argument("lost chunk index out of range");
    return bulk_coefficients_[lost];
}

std::vector<std::uint8_t> Repairer::compute_partial_slice(
    std::size_t lost, const std::vector<std::size_t>& input_indices,
    const std::vector<BulkByteView>& inputs, std::size_t symbols,
    BulkRecoveryKernel kernel) const {
    if (lost >= Structure::kN || symbols == 0U || input_indices.size() != inputs.size()) {
        throw std::invalid_argument("invalid pipeline partial request");
    }
    const std::size_t bytes = symbols * GF16::kSerializedElementSize;
    std::vector<std::uint8_t> result(Structure::kAlpha * bytes, 0U);
    const bool fused = kernel == BulkRecoveryKernel::SimdFused4 ||
                       kernel == BulkRecoveryKernel::SimdFused8;
    const auto effective = effective_bulk_recovery_kernel(fused ? BulkRecoveryKernel::Simd : kernel);
    for (std::size_t i = 0; i < input_indices.size(); ++i) {
        const auto index = input_indices[i];
        if (index >= bulk_coefficients_[lost].size() || inputs[i].data == nullptr ||
            inputs[i].size != bytes) {
            throw std::invalid_argument("invalid pipeline input view");
        }
        const auto& coefficients = bulk_coefficients_[lost][index].outputs;
        for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
            if (coefficients[output] == GF16::kZero) continue;
            auto* destination = result.data() + output * bytes;
            if (effective == BulkRecoveryKernel::Simd ||
                effective == BulkRecoveryKernel::SimdShift) {
#if WISE_CODE_HAS_AVX2_TARGET
                if (effective == BulkRecoveryKernel::Simd) {
                    accumulate_table_avx2(inputs[i].data, destination, bytes,
                                          coefficients[output],
                                          nibble_tables()[coefficients[output]]);
                } else {
                    accumulate_avx2(inputs[i].data, destination, bytes,
                                    coefficients[output]);
                }
#endif
            } else {
                for (std::size_t offset = 0; offset < bytes; offset += 2U) {
                    const auto value = static_cast<GF16::Element>(
                        (static_cast<GF16::Element>(inputs[i].data[offset]) << 8U) |
                        inputs[i].data[offset + 1U]);
                    GF16::Element current;
                    std::memcpy(&current, destination + offset, sizeof(current));
                    current = GF16::add(current, GF16::multiply(coefficients[output], value));
                    std::memcpy(destination + offset, &current, sizeof(current));
                }
            }
        }
    }
    if (effective == BulkRecoveryKernel::Simd ||
        effective == BulkRecoveryKernel::SimdShift) {
#if WISE_CODE_HAS_AVX2_TARGET
        for (std::size_t output = 0; output < Structure::kAlpha; ++output) {
            native_to_big_endian_avx2(result.data() + output * bytes, bytes);
        }
#endif
    } else {
        for (std::size_t offset = 0; offset < result.size(); offset += 2U) {
            GF16::Element value;
            std::memcpy(&value, result.data() + offset, sizeof(value));
            result[offset] = static_cast<std::uint8_t>(value >> 8U);
            result[offset + 1U] = static_cast<std::uint8_t>(value & 0xFFU);
        }
    }
    return result;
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
            throw std::invalid_argument("repair byte chunk has the wrong configured size");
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
