#pragma once

namespace adil
{
inline constexpr double minimumHostRate = 1000.0;
inline constexpr double maximumHostRate = 768000.0;
inline constexpr double maximumInternalRate = maximumHostRate * 32.0;

inline bool supportsHostRate(double rate) noexcept
{
    return rate >= minimumHostRate && rate <= maximumHostRate;
}

inline bool supportsInternalRate(double rate) noexcept
{
    return rate >= minimumHostRate && rate <= maximumInternalRate;
}
}
