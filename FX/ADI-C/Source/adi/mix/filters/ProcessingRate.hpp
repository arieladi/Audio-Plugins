// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <bit>
#include <cmath>
namespace adi::mix::filters {
inline bool validProcessingRate(double rate, int multiplier) noexcept {
    return multiplier > 0 && multiplier <= 32 && std::has_single_bit(static_cast<unsigned>(multiplier)) &&
           std::isfinite(rate) && rate >= 8000. * multiplier && rate <= 768000. * multiplier;
}
}
