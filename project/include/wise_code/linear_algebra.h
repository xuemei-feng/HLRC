#pragma once

#include "wise_code/gf16.h"

#include <cstddef>
#include <vector>

namespace ECProject::WiseCode::LinearAlgebra {

using Element = GF16::Element;

class Matrix {
public:
    Matrix() = default;
    Matrix(std::size_t rows, std::size_t columns, Element initial = GF16::kZero);

    std::size_t rows() const noexcept { return rows_; }
    std::size_t columns() const noexcept { return columns_; }
    Element& operator()(std::size_t row, std::size_t column);
    Element operator()(std::size_t row, std::size_t column) const;
    const std::vector<Element>& values() const noexcept { return values_; }

private:
    std::size_t rows_ = 0U;
    std::size_t columns_ = 0U;
    std::vector<Element> values_;
};

Matrix identity(std::size_t size);
Matrix invert(const Matrix& matrix);
std::vector<Element> solve_unique(const Matrix& matrix, const std::vector<Element>& rhs);
Matrix multiply(const Matrix& lhs, const Matrix& rhs);
std::vector<Element> multiply(const Matrix& matrix, const std::vector<Element>& vector);

}  // namespace ECProject::WiseCode::LinearAlgebra
