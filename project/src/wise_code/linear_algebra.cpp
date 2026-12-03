#include "wise_code/linear_algebra.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace ECProject::WiseCode::LinearAlgebra {

Matrix::Matrix(std::size_t rows, std::size_t columns, Element initial)
    : rows_(rows), columns_(columns), values_(rows * columns, initial) {}

Element& Matrix::operator()(std::size_t row, std::size_t column) {
    if (row >= rows_ || column >= columns_) {
        throw std::out_of_range("GF16 matrix index out of range");
    }
    return values_[row * columns_ + column];
}

Element Matrix::operator()(std::size_t row, std::size_t column) const {
    if (row >= rows_ || column >= columns_) {
        throw std::out_of_range("GF16 matrix index out of range");
    }
    return values_[row * columns_ + column];
}

Matrix identity(std::size_t size) {
    Matrix result(size, size);
    for (std::size_t index = 0; index < size; ++index) {
        result(index, index) = GF16::kOne;
    }
    return result;
}

Matrix invert(const Matrix& matrix) {
    if (matrix.rows() != matrix.columns()) {
        throw std::invalid_argument("GF16 matrix inversion requires a square matrix");
    }
    const std::size_t size = matrix.rows();
    Matrix left = matrix;
    Matrix right = identity(size);
    for (std::size_t column = 0; column < size; ++column) {
        std::size_t pivot = column;
        while (pivot < size && left(pivot, column) == GF16::kZero) {
            ++pivot;
        }
        if (pivot == size) {
            throw std::domain_error("GF16 matrix is singular");
        }
        if (pivot != column) {
            for (std::size_t index = 0; index < size; ++index) {
                std::swap(left(column, index), left(pivot, index));
                std::swap(right(column, index), right(pivot, index));
            }
        }
        const Element scale = GF16::inverse(left(column, column));
        for (std::size_t index = 0; index < size; ++index) {
            left(column, index) = GF16::multiply(left(column, index), scale);
            right(column, index) = GF16::multiply(right(column, index), scale);
        }
        for (std::size_t row = 0; row < size; ++row) {
            if (row == column || left(row, column) == GF16::kZero) {
                continue;
            }
            const Element factor = left(row, column);
            for (std::size_t index = 0; index < size; ++index) {
                left(row, index) = GF16::subtract(
                    left(row, index), GF16::multiply(factor, left(column, index)));
                right(row, index) = GF16::subtract(
                    right(row, index), GF16::multiply(factor, right(column, index)));
            }
        }
    }
    return right;
}

std::vector<Element> solve_unique(const Matrix& matrix, const std::vector<Element>& rhs) {
    if (rhs.size() != matrix.rows()) {
        throw std::invalid_argument("GF16 solve rhs dimension does not match matrix rows");
    }
    if (matrix.rows() < matrix.columns()) {
        throw std::invalid_argument("GF16 unique solve requires rows >= columns");
    }
    Matrix reduced = matrix;
    std::vector<Element> values = rhs;
    std::size_t pivot_row = 0U;
    for (std::size_t column = 0; column < matrix.columns(); ++column) {
        std::size_t pivot = pivot_row;
        while (pivot < matrix.rows() && reduced(pivot, column) == GF16::kZero) ++pivot;
        if (pivot == matrix.rows()) {
            throw std::domain_error("GF16 solve is rank deficient: matrix lacks full column rank");
        }
        if (pivot != pivot_row) {
            for (std::size_t c = 0; c < matrix.columns(); ++c) {
                std::swap(reduced(pivot, c), reduced(pivot_row, c));
            }
            std::swap(values[pivot], values[pivot_row]);
        }
        const Element scale = GF16::inverse(reduced(pivot_row, column));
        for (std::size_t c = 0; c < matrix.columns(); ++c) {
            reduced(pivot_row, c) = GF16::multiply(reduced(pivot_row, c), scale);
        }
        values[pivot_row] = GF16::multiply(values[pivot_row], scale);
        for (std::size_t row = 0; row < matrix.rows(); ++row) {
            if (row == pivot_row || reduced(row, column) == GF16::kZero) continue;
            const Element factor = reduced(row, column);
            for (std::size_t c = 0; c < matrix.columns(); ++c) {
                reduced(row, c) = GF16::subtract(
                    reduced(row, c), GF16::multiply(factor, reduced(pivot_row, c)));
            }
            values[row] = GF16::subtract(
                values[row], GF16::multiply(factor, values[pivot_row]));
        }
        ++pivot_row;
    }
    for (std::size_t row = pivot_row; row < matrix.rows(); ++row) {
        const bool zero = std::all_of(reduced.values().begin() + row * matrix.columns(),
                                      reduced.values().begin() + (row + 1U) * matrix.columns(),
                                      [](Element value) { return value == GF16::kZero; });
        if (zero && values[row] != GF16::kZero) {
            throw std::domain_error("GF16 solve is inconsistent: redundant equation disagrees");
        }
    }
    values.resize(matrix.columns());
    return values;
}

Matrix multiply(const Matrix& lhs, const Matrix& rhs) {
    if (lhs.columns() != rhs.rows()) {
        throw std::invalid_argument("GF16 matrix dimensions do not match for multiplication");
    }
    Matrix result(lhs.rows(), rhs.columns());
    for (std::size_t row = 0; row < lhs.rows(); ++row) {
        for (std::size_t inner = 0; inner < lhs.columns(); ++inner) {
            const Element value = lhs(row, inner);
            if (value == GF16::kZero) {
                continue;
            }
            for (std::size_t column = 0; column < rhs.columns(); ++column) {
                result(row, column) = GF16::add(
                    result(row, column), GF16::multiply(value, rhs(inner, column)));
            }
        }
    }
    return result;
}

std::vector<Element> multiply(const Matrix& matrix, const std::vector<Element>& vector) {
    if (matrix.columns() != vector.size()) {
        throw std::invalid_argument("GF16 matrix and vector dimensions do not match");
    }
    std::vector<Element> result(matrix.rows(), GF16::kZero);
    for (std::size_t row = 0; row < matrix.rows(); ++row) {
        for (std::size_t column = 0; column < matrix.columns(); ++column) {
            result[row] = GF16::add(
                result[row], GF16::multiply(matrix(row, column), vector[column]));
        }
    }
    return result;
}

}  // namespace ECProject::WiseCode::LinearAlgebra
