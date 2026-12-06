// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <algorithm>

namespace adic {
// Quality indices 0..5 select 1x..32x. The optional ceiling uses a fixed
// processing rate so rendering is repeatable across computers and sessions.
inline int playbackQuality(int requested, double baseRate, bool limitPlayback, bool offline) noexcept {
    int selected = std::clamp(requested, 0, 5);
    constexpr double maximumProcessingRate = 1'536'000.;
    if (limitPlayback && !offline && baseRate > 0.)
        while (selected > 0 && baseRate * (1 << selected) > maximumProcessingRate) --selected;
    return selected;
}
}
