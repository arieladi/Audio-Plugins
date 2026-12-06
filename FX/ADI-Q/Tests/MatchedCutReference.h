#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace adiq_test {
    class PivotedCutReference {
    public:
        using Coefficients = std::array<double, 5>;

        static bool lowPass(double normalizedCutoff, double quality, double numeratorZero,
                            Coefficients& result) {
            if (!std::isfinite(normalizedCutoff) || !std::isfinite(quality)
                || !std::isfinite(numeratorZero) || normalizedCutoff <= 0.0
                || normalizedCutoff >= 0.5 || quality <= 0.0 || numeratorZero < 0.0)
                return false;

            const auto quarterAngleSine = std::sin(std::numbers::pi * normalizedCutoff * 0.25);
            const auto quarterSineSquared = quarterAngleSine * quarterAngleSine;
            const auto halfSineSquared = 4.0 * quarterSineSquared * (1.0 - quarterSineSquared);
            const auto cutoffSine = 4.0 * halfSineSquared * (1.0 - halfSineSquared);
            std::array<std::array<double, 5>, 4> matrix {};
            const std::array<double, 4> positions {
                quarterSineSquared / cutoffSine, halfSineSquared / cutoffSine, 1.0, 1.0 / cutoffSine
            };
            const std::array<double, 4> ratiosSquared {
                0.0625, 0.25, 1.0, 0.25 / (normalizedCutoff * normalizedCutoff)
            };
            for (std::size_t row = 0; row < matrix.size(); ++row) {
                const auto ratioSquared = ratiosSquared[row];
                const auto power = (1.0 + numeratorZero * numeratorZero * ratioSquared)
                    / ((1.0 - ratioSquared) * (1.0 - ratioSquared) + ratioSquared / (quality * quality));
                const auto position = positions[row];
                const auto positionSquared = position * position;
                matrix[row] = { position, positionSquared, -power * position, -power * positionSquared, power - 1.0 };
                const auto inverseScale = 1.0 / std::max({ std::abs(matrix[row][0]), std::abs(matrix[row][1]),
                                                         std::abs(matrix[row][2]), std::abs(matrix[row][3]) });
                for (auto& entry : matrix[row])
                    entry *= inverseScale;
            }
            if (!solve(matrix))
                return false;
            std::array<double, 3> numerator {}, denominator {};
            if (!factor(matrix[0][4] / cutoffSine, matrix[1][4] / (cutoffSine * cutoffSine), numerator)
                || !factor(matrix[2][4] / cutoffSine, matrix[3][4] / (cutoffSine * cutoffSine), denominator))
                return false;
            const auto inverse = 1.0 / denominator[0];
            const Coefficients candidate { denominator[1] * inverse, denominator[2] * inverse,
                                           numerator[0] * inverse, numerator[1] * inverse, numerator[2] * inverse };
            if (!stable(candidate))
                return false;
            result = candidate;
            return true;
        }

        static Coefficients toSVF(const Coefficients& coefficients) {
            const auto dcDenominator = 1.0 + coefficients[0] + coefficients[1];
            const auto nyquistDenominator = 1.0 - coefficients[0] + coefficients[1];
            const auto integrator = 0.5 * dcDenominator;
            const auto coupling = std::sqrt(nyquistDenominator / dcDenominator);
            return { coefficients[2] / integrator, integrator, coupling,
                     coupling * (coefficients[2] - coefficients[3] + coefficients[4]) / nyquistDenominator,
                     (coefficients[2] + coefficients[3] + coefficients[4]) / dcDenominator };
        }

    private:
        static bool solve(std::array<std::array<double, 5>, 4>& matrix) {
            for (std::size_t column = 0; column < matrix.size(); ++column) {
                auto pivot = column;
                for (std::size_t row = column + 1; row < matrix.size(); ++row)
                    if (std::abs(matrix[row][column]) > std::abs(matrix[pivot][column]))
                        pivot = row;
                if (std::abs(matrix[pivot][column]) < 1.0e-12)
                    return false;
                std::swap(matrix[pivot], matrix[column]);
                const auto inverse = 1.0 / matrix[column][column];
                for (std::size_t entry = column; entry < 5; ++entry)
                    matrix[column][entry] *= inverse;
                for (std::size_t row = 0; row < matrix.size(); ++row) {
                    if (row == column)
                        continue;
                    const auto multiplier = matrix[row][column];
                    for (std::size_t entry = column; entry < 5; ++entry)
                        matrix[row][entry] -= multiplier * matrix[column][entry];
                }
            }
            return true;
        }

        static bool factor(double linear, double quadratic, std::array<double, 3>& result) {
            const auto nyquist = 1.0 + linear + quadratic;
            if (!std::isfinite(nyquist) || nyquist <= 0.0)
                return false;
            if (quadratic > 0.0 && linear < 0.0 && -linear < 2.0 * quadratic
                && 1.0 - linear * linear / (4.0 * quadratic) <= 0.0)
                return false;
            const auto root = std::sqrt(nyquist);
            const auto outer = 0.5 * (1.0 + root);
            const auto discriminant = outer * outer - 0.25 * quadratic;
            if (!std::isfinite(discriminant) || discriminant < 0.0)
                return false;
            const auto leading = 0.5 * (outer + std::sqrt(discriminant));
            result = { leading, 0.5 * (1.0 - root), quadratic / (16.0 * leading) };
            return true;
        }

        static bool stable(const Coefficients& coefficients) {
            return std::all_of(coefficients.begin(), coefficients.end(), [](double value) { return std::isfinite(value); })
                && std::abs(coefficients[1]) < 1.0
                && 1.0 + coefficients[0] + coefficients[1] > 0.0
                && 1.0 - coefficients[0] + coefficients[1] > 0.0;
        }
    };
}




