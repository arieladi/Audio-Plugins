// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <bit>
#include <cstdint>
#include <limits>

namespace adi::mix::filters {
inline bool finiteFloat(float value) noexcept {
    static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == sizeof(std::uint32_t));
    constexpr std::uint32_t exponent = 0x7f800000U;
    return (std::bit_cast<std::uint32_t>(value) & exponent) != exponent;
}
// These engines publish float even for double I/O. An unrepresentable input
// must become silence before it enters a recursive state, never NaN/Inf.
template <class T> float finiteInput(T sample) noexcept {
    const auto value = static_cast<float>(sample);
    return finiteFloat(value) ? value : 0.f;
}
template <class T> void sanitizeProgramme(T *const *main, int offset, int frames) noexcept {
    for (int ch = 0; ch < 2; ++ch)
        for (int i = offset; i < offset + frames; ++i)
            if (!finiteFloat(static_cast<float>(main[ch][i])))
                main[ch][i] = T{};
}
} // namespace adi::mix::filters
