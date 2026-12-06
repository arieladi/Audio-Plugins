#pragma once

#include <complex>

namespace still
{
class SensitivityMath
{
public:
    static std::complex<float> unitDelay(float positiveAngle) noexcept;
};
}
