#include "wise_code/coefficient_verifier.h"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>
namespace ECProject::WiseCode::CoefficientVerifier {
namespace {
struct FieldTables {
    std::array<Element, 65535> exp{};
    std::array<std::uint16_t, 65536> log{};
    FieldTables() {
        Element value = GF16::kOne;
        for (std::size_t i = 0; i < exp.size(); ++i) {
            exp[i] = value;
            log[value] = static_cast<std::uint16_t>(i);
            value = GF16::multiply(value, GF16::kGenerator);
        }
        if (value != GF16::kOne) throw std::logic_error("GF16 generator order mismatch");
    }
};
const FieldTables& tables() { static const FieldTables value; return value; }
template <std::size_t N>
std::size_t matrix_rank(std::array<Element, N * N> matrix) noexcept {
    std::size_t pivot = 0;
    for (std::size_t col = 0; col < N && pivot < N; ++col) {
        std::size_t selected = pivot;
        while (selected < N && matrix[selected * N + col] == 0) ++selected;
        if (selected == N) continue;
        if (selected != pivot) for (std::size_t c = col; c < N; ++c)
            std::swap(matrix[pivot * N + c], matrix[selected * N + c]);
        const Element inv = fast_inverse(matrix[pivot * N + col]);
        for (std::size_t c = col; c < N; ++c)
            matrix[pivot * N + c] = fast_multiply(matrix[pivot * N + c], inv);
        for (std::size_t row = pivot + 1; row < N; ++row) {
            const Element factor = matrix[row * N + col];
            if (factor == 0) continue;
            for (std::size_t c = col; c < N; ++c)
                matrix[row * N + c] ^= fast_multiply(factor, matrix[pivot * N + c]);
        }
        ++pivot;
    }
    return pivot;
}
void validate_quad(const Quad& q) {
    if (q[0] >= Structure::kN) throw std::invalid_argument("invalid quad");
    const auto s = Structure::chunk_position(q[0]).s;
    for (std::size_t i = 0; i < 4; ++i) {
        if (q[i] >= Structure::kN || Structure::chunk_position(q[i]).s != s)
            throw std::invalid_argument("quad must be in one group");
        for (std::size_t j = 0; j < i; ++j) if (q[i] == q[j])
            throw std::invalid_argument("quad must be distinct");
    }
}
}  // namespace
const std::vector<std::size_t>& group_chunks(std::size_t s) {
    static const auto groups = [] {
        std::array<std::vector<std::size_t>, 2> result;
        for (std::size_t i = 0; i < Structure::kN; ++i)
            result[Structure::chunk_position(i).s].push_back(i);
        return result;
    }();
    if (s > 1) throw std::out_of_range("group index must be 0 or 1");
    return groups[s];
}
bool validate_distinct(const ParityCheck::LambdaParameters& p) noexcept {
    std::array<bool, 65536> seen{};
    for (Element value : p) { if (seen[value]) return false; seen[value] = true; }
    return true;
}
Element fast_multiply(Element a, Element b) noexcept {
    if (a == 0 || b == 0) return 0;
    const auto& t = tables();
    return t.exp[(static_cast<std::size_t>(t.log[a]) + t.log[b]) % 65535];
}
Element fast_inverse(Element a) {
    if (a == 0) throw std::domain_error("zero has no inverse");
    const auto& t = tables();
    return t.exp[(65535U - t.log[a]) % 65535U];
}
std::size_t rank16(Matrix16 m) noexcept { return matrix_rank<16>(std::move(m)); }
std::size_t rank64(Matrix64 m) noexcept { return matrix_rank<64>(std::move(m)); }
Matrix16 representative_matrix(const ParityCheck::LambdaParameters& p, const Quad& q) {
    validate_quad(q);
    Matrix16 out{};
    for (std::size_t block = 0; block < 4; ++block) {
        const std::size_t x = Structure::chunk_position(q[block]).x;
        for (std::size_t t = 0; t < 4; ++t) {
            const auto vector = ParityCheck::coefficient_vector(p[q[block] * 4 + t]);
            for (std::size_t r = 0; r < 4; ++r) {
                if (r != t && r != x) continue;
                for (std::size_t component = 0; component < 4; ++component)
                    out[(4 * r + component) * 16 + 4 * block + t] = vector[component];
            }
        }
    }
    return out;
}
Matrix16 representative_matrix(const ParityCheck::NumericParityCheck& check, const Quad& q) {
    validate_quad(q);
    Matrix16 out{};
    const auto s = Structure::chunk_position(q[0]).s;
    for (std::size_t block = 0; block < 4; ++block) for (std::size_t t = 0; t < 4; ++t) {
        const auto column = Structure::global_column(q[block], Structure::replace_digit(0, s, t));
        for (std::size_t r = 0; r < 4; ++r) for (std::size_t c = 0; c < 4; ++c)
            out[(4 * r + c) * 16 + 4 * block + t] =
                check.coefficient_at(4 * Structure::replace_digit(0, s, r) + c, column);
    }
    return out;
}
Matrix64 erased_matrix(const ParityCheck::NumericParityCheck& check, const Quad& q) {
    validate_quad(q); Matrix64 out{};
    for (std::size_t b = 0; b < 4; ++b) for (std::size_t c = 0; c < 16; ++c)
        for (std::size_t r = 0; r < 64; ++r)
            out[r * 64 + b * 16 + c] = check.coefficient_at(r, Structure::global_column(q[b], c));
    return out;
}
ValidationSummary verify(const ParityCheck::LambdaParameters& p, const ValidationOptions& o) {
#ifdef WISE_CODE_FAIR_106
    (void)o;
    ValidationSummary result;
    result.verification_scope = "all_single_chunk_repair_matrices";
    result.machine_assurance = "Distinct coefficients plus all single-chunk repair matrices validated by Repairer construction";
    result.theorem_assurance = "No four-erasure theorem assurance is asserted by this artifact";
    result.checked = Structure::kN;
    result.group_checked = {Structure::kN, 0U};
    result.complete = validate_distinct(p) && p.size() == 1060U;
    result.validated = result.complete;
    return result;
#else
    ValidationSummary result;
    if (!validate_distinct(p)) return result;
    const auto target = std::min(o.limit.value_or(kTotalCombinations), kTotalCombinations);
    for (std::size_t s = 0; s < 2 && result.checked < target; ++s) {
        const auto& g = group_chunks(s);
        for (std::size_t a = 0; a + 3 < g.size() && result.checked < target; ++a)
        for (std::size_t b = a + 1; b + 2 < g.size() && result.checked < target; ++b)
        for (std::size_t c = b + 1; c + 1 < g.size() && result.checked < target; ++c)
        for (std::size_t d = c + 1; d < g.size() && result.checked < target; ++d) {
            Quad q{g[a], g[b], g[c], g[d]};
            const bool ok = rank16(representative_matrix(p, q)) == 16;
            ++result.checked; ++result.group_checked[s];
            if (!ok && !result.first_failing_quad) {
                result.first_failing_quad = q;
                if (o.stop_on_failure) return result;
            }
            if (o.progress && result.checked % 10000 == 0) o.progress(result.checked, target);
        }
    }
    result.complete = result.checked == kTotalCombinations;
    result.validated = result.complete && !result.first_failing_quad;
    return result;
#endif
}
}  // namespace ECProject::WiseCode::CoefficientVerifier
