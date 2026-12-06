#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>
#include <span>

namespace adiview {
enum class ScopeChannel { Stereo, Left, Right, Mid, Side, MidSide };

constexpr bool scopeIsPair(ScopeChannel channel) noexcept
{
    return channel==ScopeChannel::Stereo || channel==ScopeChannel::MidSide;
}

inline double finiteScopeValue(float sample) noexcept
{
    return (std::bit_cast<std::uint32_t>(sample)&0x7f800000u)==0x7f800000u ? 0. : static_cast<double>(sample);
}

// Fold the simultaneous signed samples before deriving any extrema. A selected
// mono channel appears identically on both sides of a later stereo comparison.
inline std::span<const float> scopeProjection(std::span<const float> left,std::span<const float> right,
                                            ScopeChannel channel,bool rightTrace,std::span<float> scratch)
{
    if (right.empty()) right=left;
    if (channel==ScopeChannel::Stereo) return rightTrace ? right : left;
    if (channel==ScopeChannel::Left) return left;
    if (channel==ScopeChannel::Right) return right;
    const auto count=std::min({left.size(),right.size(),scratch.size()});
    if (channel==ScopeChannel::Mid || (channel==ScopeChannel::MidSide && !rightTrace)) {
        for (std::size_t i=0;i<count;++i) scratch[i]=static_cast<float>((finiteScopeValue(left[i])+finiteScopeValue(right[i]))*.5);
    } else {
        for (std::size_t i=0;i<count;++i) scratch[i]=static_cast<float>((finiteScopeValue(left[i])-finiteScopeValue(right[i]))*.5);
    }
    return scratch.first(count);
}
}
