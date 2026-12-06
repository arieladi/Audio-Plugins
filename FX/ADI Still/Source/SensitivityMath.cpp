#include "SensitivityMath.h"

#include <cmath>

namespace still
{
std::complex<float> SensitivityMath::unitDelay(float positiveAngle) noexcept
{
    return { std::cos(positiveAngle), -std::sin(positiveAngle) };
}
}
