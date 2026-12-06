#pragma once

#include "SensitivityMath.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <stdexcept>

namespace stillTests
{
struct SensitivityMathResults
{
    std::size_t equationValues = 0;
    double maximumAnalyticComponentError = 0.0;
    double maximumUnitMagnitudeError = 0.0;
};

inline SensitivityMathResults checkSensitivityMath()
{
    SensitivityMathResults result;
    const auto check = [&](float angle)
    {
        const auto actual = still::SensitivityMath::unitDelay(angle);
        const auto expectedReal = std::cos(static_cast<long double>(angle));
        const auto expectedImaginary = -std::sin(static_cast<long double>(angle));
        const auto error = std::max(std::abs(static_cast<long double>(actual.real()) - expectedReal),
                                   std::abs(static_cast<long double>(actual.imag()) - expectedImaginary));
        const auto magnitudeError = std::abs(std::hypot(static_cast<double>(actual.real()),
                                                       static_cast<double>(actual.imag())) - 1.0);
        if (error > 2.0e-7L || magnitudeError > 2.0e-7)
            throw std::runtime_error("Analytical unit delay exceeds the float trigonometric error bound.");
        result.maximumAnalyticComponentError = std::max(result.maximumAnalyticComponentError, static_cast<double>(error));
        result.maximumUnitMagnitudeError = std::max(result.maximumUnitMagnitudeError, magnitudeError);
        ++result.equationValues;
    };
    const auto pi = std::acos(-1.0);
    for (int position = -65536; position <= 65536; ++position)
        check(static_cast<float>(pi * static_cast<double>(position) / 16384.0));
    for (const auto rate : { 44100.0, 48000.0, 96000.0, 192000.0, 384000.0 })
        for (int bin = 0; bin <= 65536; ++bin)
            check(static_cast<float>((2.0 * pi / (4.0 * rate)) * (rate * 0.5 * bin / 65536.0)));
    for (const auto angle : { 0.0f, -0.0f, std::numeric_limits<float>::min(), 0.001f, 8192.0f })
        check(angle);
    for (const auto angle : { 0.0f, -0.0f })
    {
        const auto actual = still::SensitivityMath::unitDelay(angle);
        if (actual.real() != 1.0f || actual.imag() != 0.0f || std::signbit(actual.imag()) == std::signbit(angle))
            throw std::runtime_error("Unit delay must conjugate signed zero exactly.");
    }
    for (const auto angle : { std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() })
    {
        const auto actual = still::SensitivityMath::unitDelay(angle);
        if (!std::isnan(actual.real()) || !std::isnan(actual.imag()))
            throw std::runtime_error("Undefined unit-delay angles must remain non-finite.");
    }
    return result;
}
}
