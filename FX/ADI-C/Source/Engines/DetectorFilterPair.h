// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "../adi/mix/filters/PackedDfi.hpp"
#include <array>

namespace adic {
// The slow and fast key filters see different input samples. Each uses its own
// double Direct Form I history and rounds its output to float once.
class DetectorFilterPair {
public:
    using Coefficients = adi::mix::filters::Coefficients;

    bool setCoefficients(const Coefficients& slow, const Coefficients& fast) noexcept {
        if (!adi::mix::filters::validCoefficients(slow) || !adi::mix::filters::validCoefficients(fast)) return false;
#if ADI_FILTERS_HAS_PACKED_DFI
        pair.configure(slow, fast);
#else
        slowFilter.setCoefficients(slow);
        fastFilter.setCoefficients(fast);
#endif
        return true;
    }

    void reset() noexcept {
#if ADI_FILTERS_HAS_PACKED_DFI
        pair.x1 = pair.x2 = pair.y1 = pair.y2 = _mm_setzero_pd();
#else
        slowFilter.reset();
        fastFilter.reset();
#endif
    }

    std::array<float, 2> process(float slowInput, float fastInput) noexcept {
#if ADI_FILTERS_HAS_PACKED_DFI
        return pair.process(slowInput, fastInput);
#else
        return {slowFilter.processFinite(slowInput), fastFilter.processFinite(fastInput)};
#endif
    }

private:
#if ADI_FILTERS_HAS_PACKED_DFI
    adi::mix::filters::detail::PackedDfi pair;
#else
    adi::mix::filters::DfiSection slowFilter, fastFilter;
#endif
};
}
