#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ECProject::WiseCode::GF16 {

using Element = std::uint16_t;

inline constexpr std::uint32_t kPolynomial = 0x1100BU;
inline constexpr Element kReductionPolynomial = 0x100BU;
inline constexpr Element kZero = 0x0000U;
inline constexpr Element kOne = 0x0001U;
inline constexpr Element kGenerator = 0x0002U;
inline constexpr std::size_t kSerializedElementSize = 2U;

constexpr Element add(Element lhs, Element rhs) noexcept { return lhs ^ rhs; }
constexpr Element subtract(Element lhs, Element rhs) noexcept { return lhs ^ rhs; }
constexpr Element negate(Element value) noexcept { return value; }

Element multiply(Element lhs, Element rhs) noexcept;
Element pow(Element base, std::uint32_t exponent) noexcept;
Element inverse(Element value);

void append_big_endian(Element value, std::vector<std::uint8_t>& output);
std::vector<std::uint8_t> serialize_big_endian(const std::vector<Element>& elements);
std::vector<Element> deserialize_big_endian(const std::uint8_t* bytes, std::size_t size);
std::vector<Element> deserialize_big_endian(const std::vector<std::uint8_t>& bytes);

}  // namespace ECProject::WiseCode::GF16
