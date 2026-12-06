#pragma once

#include <algorithm>
#include <cmath>

namespace adiq
{
inline double noteFrequency(double note)
{
    return 440.0 * std::exp2((note - 69.0) / 12.0);
}

inline double frequencyNote(double frequency)
{
    return 69.0 + 12.0 * std::log2(std::max(1.0e-12, frequency) / 440.0);
}

inline bool blackPianoKey(int note)
{
    const auto pitch = (note % 12 + 12) % 12;
    return pitch == 1 || pitch == 3 || pitch == 6 || pitch == 8 || pitch == 10;
}

inline double nearestNoteFrequency(double frequency)
{
    return std::clamp(noteFrequency(std::round(frequencyNote(frequency))), 10.0, 30000.0);
}
}
