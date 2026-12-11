#pragma once

#include "../../../Shared/DecimalFloat.h"
#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>
#include <string>

namespace adiq
{
namespace frequency_text_detail
{
inline std::optional<double> decimal(juce::String text)
{
    text = text.trim();
    if (text.startsWithChar('+'))
    {
        text = text.substring(1);
        if (text.startsWithChar('-') || text.startsWithChar('+')) return {};
    }
    if (text.isEmpty()) return {};
    const auto bytes = text.toStdString();
    double value = 0.0;
    const auto result = adi::fromCharsFloat(bytes.data(), bytes.data() + bytes.size(), value);
    if (result.ec != std::errc() || result.ptr != bytes.data() + bytes.size() || !std::isfinite(value))
        return {};
    return value;
}

inline bool digit(juce::juce_wchar character)
{
    return character >= '0' && character <= '9';
}
}

inline std::optional<double> parseFrequencyText(juce::String text)
{
    text = text.trim().toLowerCase();
    if (text.isEmpty() || text.length() > 128) return {};
    if (text[0] >= 'a' && text[0] <= 'g')
    {
        constexpr std::array<int, 7> semitones { 9, 11, 0, 2, 4, 5, 7 };
        auto semitone = semitones[static_cast<size_t>(text[0] - 'a')];
        auto remainder = text.substring(1).trimStart();
        if (remainder.startsWithChar('#')) { ++semitone; remainder = remainder.substring(1).trimStart(); }
        else if (remainder.startsWithChar('b')) { --semitone; remainder = remainder.substring(1).trimStart(); }
        int position = remainder.startsWithChar('-') || remainder.startsWithChar('+') ? 1 : 0;
        const auto firstDigit = position;
        while (position < remainder.length() && frequency_text_detail::digit(remainder[position])) ++position;
        if (position == firstDigit) return {};
        const auto octave = frequency_text_detail::decimal(remainder.substring(0, position));
        if (!octave || *octave < -100.0 || *octave > 100.0) return {};
        remainder = remainder.substring(position).trim();
        double cents = 0.0;
        if (remainder.isNotEmpty())
        {
            if (!remainder.startsWithChar('+') && !remainder.startsWithChar('-')) return {};
            for (const auto* suffix : { "cents", "cent", "c" })
                if (remainder.endsWith(suffix))
                {
                    remainder = remainder.dropLastCharacters(static_cast<int>(std::char_traits<char>::length(suffix))).trimEnd();
                    break;
                }
            const auto parsedCents = frequency_text_detail::decimal(remainder);
            if (!parsedCents) return {};
            cents = *parsedCents;
        }
        const auto frequency = 440.0 * std::exp2(((*octave + 1.0) * 12.0 + semitone - 69.0) / 12.0 + cents / 1200.0);
        if (std::isfinite(frequency) && frequency > 0.0) return frequency;
        return {};
    }
    double multiplier = 1.0;
    if (text.endsWith("khz")) { multiplier = 1000.0; text = text.dropLastCharacters(3); }
    else if (text.endsWithChar('k')) { multiplier = 1000.0; text = text.dropLastCharacters(1); }
    else if (text.endsWith("hz")) text = text.dropLastCharacters(2);
    const auto number = frequency_text_detail::decimal(text);
    if (!number) return {};
    const auto frequency = *number * multiplier;
    if (std::isfinite(frequency) && frequency > 0.0) return frequency;
    return {};
}

inline juce::String frequencyText(double frequency)
{
    if (!std::isfinite(frequency) || frequency <= 0.0) return "-- Hz";
    auto decimals = std::clamp(4 - static_cast<int>(std::floor(std::log10(frequency))), 0, 12);
    const auto scale = std::pow(10.0, decimals);
    const auto rounded = std::round(frequency * scale) / scale;
    if (rounded > 0.0) decimals = std::clamp(4 - static_cast<int>(std::floor(std::log10(rounded))), 0, 12);
    return juce::String(frequency, decimals) + " Hz";
}

inline juce::String pitchText(double frequency)
{
    if (!std::isfinite(frequency) || frequency <= 0.0) return "--";
    const auto pitch = 69.0 + 12.0 * (std::log2(frequency) - std::log2(440.0));
    const auto nearest = static_cast<int>(std::round(pitch));
    const auto cents = static_cast<int>(std::round((pitch - nearest) * 100.0));
    constexpr std::array<const char*, 12> names { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return juce::String(names[static_cast<size_t>((nearest % 12 + 12) % 12)])
        + juce::String(static_cast<int>(std::floor(nearest / 12.0)) - 1)
        + (cents >= 0 ? " +" : " -") + juce::String(std::abs(cents)).paddedLeft('0', 2);
}
}
