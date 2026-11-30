#include "wise_code/gf16.h"

extern "C" {
#include <gf_complete.h>
}

#include <array>
#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using ECProject::WiseCode::GF16::Element;
namespace GF16 = ECProject::WiseCode::GF16;

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_constants_and_basic_operations() {
    static_assert(GF16::kPolynomial == 0x1100BU);
    static_assert(GF16::kReductionPolynomial == 0x100BU);
    static_assert(GF16::kZero == 0x0000U);
    static_assert(GF16::kOne == 0x0001U);
    static_assert(GF16::kGenerator == 0x0002U);
    static_assert(sizeof(Element) == 2U);

    for (std::uint32_t value = 0; value <= 0xFFFFU; ++value) {
        const Element element = static_cast<Element>(value);
        require(GF16::add(element, element) == GF16::kZero, "self addition failed");
        require(GF16::add(element, GF16::kZero) == element, "additive zero failed");
        require(GF16::subtract(element, element) == GF16::kZero, "self subtraction failed");
        require(GF16::negate(element) == element, "negation identity failed");
        require(GF16::multiply(element, GF16::kOne) == element, "multiplicative identity failed");
        require(GF16::multiply(element, GF16::kZero) == GF16::kZero, "multiplicative zero failed");
    }
}

void test_random_field_laws() {
    std::mt19937 generator(0x57495345U);
    std::uniform_int_distribution<std::uint32_t> distribution(0U, 0xFFFFU);
    for (unsigned iteration = 0; iteration < 20000U; ++iteration) {
        const Element a = static_cast<Element>(distribution(generator));
        const Element b = static_cast<Element>(distribution(generator));
        const Element c = static_cast<Element>(distribution(generator));
        require(GF16::multiply(a, b) == GF16::multiply(b, a), "commutativity failed");
        require(GF16::multiply(a, GF16::add(b, c)) ==
                    GF16::add(GF16::multiply(a, b), GF16::multiply(a, c)),
                "distributivity failed");
    }
}

void test_pow_inverse_and_generator_order() {
    require(GF16::pow(GF16::kZero, 0U) == GF16::kOne, "zero-to-zero convention failed");
    for (std::uint32_t value = 1U; value <= 0xFFFFU; ++value) {
        const Element element = static_cast<Element>(value);
        const Element inv = GF16::inverse(element);
        require(GF16::multiply(element, inv) == GF16::kOne, "inverse failed");
        require(GF16::pow(element, 0xFFFFU) == GF16::kOne, "Fermat power failed");
    }

    bool zero_inverse_rejected = false;
    try {
        static_cast<void>(GF16::inverse(GF16::kZero));
    } catch (const std::domain_error&) {
        zero_inverse_rejected = true;
    }
    require(zero_inverse_rejected, "zero inverse was not rejected");

    require(GF16::pow(GF16::kGenerator, 0xFFFFU) == GF16::kOne,
            "generator does not have an order dividing 65535");
    for (const std::uint32_t prime_factor : std::array<std::uint32_t, 4>{3U, 5U, 17U, 257U}) {
        require(GF16::pow(GF16::kGenerator, 0xFFFFU / prime_factor) != GF16::kOne,
                "generator is not primitive");
    }
}

void test_serialization() {
    const std::vector<Element> values{0x0000U, 0x0001U, 0x1234U, 0xABCDU, 0xFFFFU};
    const std::vector<std::uint8_t> expected{
        0x00U, 0x00U, 0x00U, 0x01U, 0x12U, 0x34U, 0xABU, 0xCDU, 0xFFU, 0xFFU};
    const auto encoded = GF16::serialize_big_endian(values);
    require(encoded == expected, "known big-endian serialization failed");
    require(GF16::deserialize_big_endian(encoded) == values, "serialization round trip failed");
    require(GF16::deserialize_big_endian(nullptr, 0U).empty(), "empty chunk failed");

    bool odd_length_rejected = false;
    try {
        static_cast<void>(GF16::deserialize_big_endian(std::vector<std::uint8_t>{0x12U}));
    } catch (const std::invalid_argument&) {
        odd_length_rejected = true;
    }
    require(odd_length_rejected, "odd byte length was not rejected");
}

void test_gf_complete_cross_check() {
    gf_t reference{};
    require(gf_init_hard(&reference, 16, GF_MULT_DEFAULT, GF_REGION_DEFAULT,
                         GF_DIVIDE_DEFAULT, GF16::kPolynomial, 0, 0, nullptr, nullptr) == 1,
            "GF-Complete initialization failed");

    std::mt19937 generator(0x4746434DU);
    std::uniform_int_distribution<std::uint32_t> distribution(0U, 0xFFFFU);
    for (unsigned iteration = 0; iteration < 10000U; ++iteration) {
        const Element lhs = static_cast<Element>(distribution(generator));
        const Element rhs = static_cast<Element>(distribution(generator));
        const Element reference_product = static_cast<Element>(reference.multiply.w32(&reference, lhs, rhs));
        require(GF16::multiply(lhs, rhs) == reference_product, "GF-Complete multiplication mismatch");
        if (lhs != GF16::kZero) {
            const Element reference_inverse = static_cast<Element>(reference.inverse.w32(&reference, lhs));
            require(GF16::inverse(lhs) == reference_inverse, "GF-Complete inverse mismatch");
        }
    }
    gf_free(&reference, 0);
}

}  // namespace

int main() {
    try {
        test_constants_and_basic_operations();
        test_random_field_laws();
        test_pow_inverse_and_generator_order();
        test_serialization();
        test_gf_complete_cross_check();
        std::cout << "WiseCode GF16 tests passed, including GF-Complete cross-check\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WiseCode GF16 test failure: " << error.what() << '\n';
        return 1;
    }
}
