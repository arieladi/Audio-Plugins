// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace adiview {
struct PhraseCell {
    float rms{}, minimum{}, maximum{};
};
struct PhraseFrame {
    static constexpr int count=2048;
    std::array<PhraseCell,count> cells{};
    double millisecondsPerCell{};
    std::int64_t firstSample{}, endSample{};
};
struct PhraseBurst {
    int begin{}, end{}, peakAt{};
    float rmsDb{}, peakDb{}, loudest50Db{};
};
struct PhraseGap {
    int begin{}, end{};
    double milliseconds{};
};
struct PhraseSummary {
    int burstCount{}, gapCount{};
    float loudest50Db{-140.f};
    double shortestGapMs{}, longestGapMs{};
};
struct PhraseReadout {
    std::vector<PhraseBurst> bursts;
    std::vector<PhraseGap> gaps;
};
// Called once on freezing a complete one-, two- or four-bar capture.
bool phraseWindowCanContainBurst(double seconds) noexcept;
PhraseReadout measureFrozenPhrase(const PhraseFrame&);
PhraseSummary summarizePhrase(const PhraseReadout&);
}
