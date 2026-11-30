#include "wise_code/gf16.h"

#include <stdexcept>

namespace ECProject::WiseCode::GF16 {

Element multiply(Element lhs, Element rhs) noexcept {
    Element result = kZero;
    for (unsigned bit = 0; bit < 16U; ++bit) {
        if ((rhs & 1U) != 0U) {
            result ^= lhs;
        }
        const bool carry = (lhs & 0x8000U) != 0U;
        lhs = static_cast<Element>(lhs << 1U);
        if (carry) {
            lhs ^= kReductionPolynomial;
        }
        rhs = static_cast<Element>(rhs >> 1U);
    }
    return result;
}

Element pow(Element base, std::uint32_t exponent) noexcept {
    Element result = kOne;
    while (exponent != 0U) {
        if ((exponent & 1U) != 0U) {
            result = multiply(result, base);
        }
        base = multiply(base, base);
        exponent >>= 1U;
    }
    return result;
}

Element inverse(Element value) {
    if (value == kZero) {
        throw std::domain_error("GF(2^16) zero has no multiplicative inverse");
    }
    return pow(value, 0xFFFEU);
}

void append_big_endian(Element value, std::vector<std::uint8_t>& output) {
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

std::vector<std::uint8_t> serialize_big_endian(const std::vector<Element>& elements) {
    std::vector<std::uint8_t> result;
    result.reserve(elements.size() * kSerializedElementSize);
    for (const Element value : elements) {
        append_big_endian(value, result);
    }
    return result;
}

std::vector<Element> deserialize_big_endian(const std::uint8_t* bytes, std::size_t size) {
    if ((size % kSerializedElementSize) != 0U) {
        throw std::invalid_argument("GF(2^16) byte chunks must have even length");
    }
    if (size != 0U && bytes == nullptr) {
        throw std::invalid_argument("GF(2^16) byte chunk pointer is null");
    }

    std::vector<Element> result;
    result.reserve(size / kSerializedElementSize);
    for (std::size_t offset = 0; offset < size; offset += kSerializedElementSize) {
        result.push_back(static_cast<Element>(
            (static_cast<Element>(bytes[offset]) << 8U) |
            static_cast<Element>(bytes[offset + 1U])));
    }
    return result;
}

std::vector<Element> deserialize_big_endian(const std::vector<std::uint8_t>& bytes) {
    return deserialize_big_endian(bytes.data(), bytes.size());
}

}  // namespace ECProject::WiseCode::GF16
