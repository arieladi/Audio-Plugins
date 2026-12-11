// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "AtomicSharedPtr.h"
#include "ScopeChannel.h"
#include "FrozenPhrase.h"
#include <optional>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace adiview {

inline constexpr double spectrumDisplayUpperHz = 24000.;

enum AnalysisDemand : std::uint32_t {
    Spectrum = 1u, Scope = 2u, Levels = 4u, Phase = 8u, Loudness = 16u, Bars = 32u,
    Waveform = 64u, LoudnessHistory = 128u, Spectrogram = 256u, ExtendedSpectrum = 512u, MeterA = 1024u, MeterC = 2048u, MeterK = 4096u
};

inline std::uint32_t meterDemand(int weighting) noexcept {
    return Levels | (weighting >= 1 && weighting <= 3 ? unsigned(MeterA) << (weighting-1) : 0u);
}

struct ScopeColumn {
    float minimum = 0, maximum = 0;
    std::int64_t firstSample = 0, lastSample = 0; // both inclusive
};
struct PhasePoint { float left = 0, right = 0; };
struct WaveformColumn { float envelope = 0; std::array<float,3> bands {}; };
struct LoudnessPoint { std::int64_t endSample = 0; float momentaryLufs = -200, shortTermLufs = -200; };
inline constexpr std::array<float, 30> thirdOctaveHz {
    25, 31.5f, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630,
    800, 1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500, 16000, 20000
};
struct ThirdOctaveFrame {
    std::array<float, 30> db, heldDb;
    std::array<float, 4> meterDb {-200,-200,-200,-200}; // RMS L, peak L, peak R, RMS R
    std::array<bool, 4> meterOver {};
    float pitchHz = 0; // 0 when the capture has no reliable pitch
    std::vector<float> cycle; // zero-crossing-aligned period, first and last point included
    ThirdOctaveFrame() { db.fill(-200); heldDb.fill(-200); }
};
enum class ScopeTrigger { Free, Rising, Falling, Internal };
struct ScopeSettings {
    ScopeTrigger trigger = ScopeTrigger::Free;
    ScopeChannel channel = ScopeChannel::Left;
    double seconds = 0.05, internalHz = 20, holdoffSeconds = 0.001;
    float threshold = 0, gain = 1;
    bool removeDc = false;
    bool completeWindow = false, clockEdges = false, phrase = false;
    bool operator==(const ScopeSettings&) const = default;
};
struct SpectrogramColumn {
    static constexpr std::size_t bands = 256;
    std::array<std::uint8_t,bands> level {}; // bottom to top, -96 to 0 dBFS
    std::int64_t endSample = 0;
};
struct AnalysisSnapshot {
    std::uint32_t demand = 0;
    std::uint64_t epoch = 0;
    std::int64_t firstSample = 0, endSample = 0; // contiguous stream, end exclusive
    double sampleRate = 0, binHz = 0;
    std::vector<float> spectrumDb;
    // Chronological, 30 columns per second. Retained immutable columns are shared between frames.
    std::vector<std::shared_ptr<const SpectrogramColumn>> spectrogram;
    std::vector<ScopeColumn> scope;
    std::vector<ScopeColumn> scopeRight;
    // First sample of the building sweep, including while the previous sweep is displayed.
    std::optional<std::int64_t> pendingScopeStart;
    bool scopeMidSide = false;
    std::shared_ptr<const PhraseFrame> phraseFrame;
    std::optional<PhraseSummary> frozenPhrase;
    std::vector<PhasePoint> phase;
    ThirdOctaveFrame bars;
    std::vector<WaveformColumn> waveform; // oldest first; 256 columns per second, last 2 s
    std::int64_t waveformEndSample = 0;
    std::vector<LoudnessPoint> loudnessHistory; // chronological; 100 ms observations, last 60 s
    std::array<float, 2> peakDb {-200, -200}, rmsDb {-200, -200};
    std::array<float, 2> maximumPeakDb {-200,-200}, heldPeakDb {-200,-200}, dynamicDb {};
    std::array<std::array<float,2>,3> weightedRmsDb {{{-200,-200},{-200,-200},{-200,-200}}};
    const std::array<float,2>& meterRms(int weighting) const noexcept {
        return weighting>=1 && weighting<=3 ? weightedRmsDb[static_cast<std::size_t>(weighting-1)] : rmsDb;
    }
    float balanceDb = 0;
    float correlation = 0, momentaryLufs = -200, shortTermLufs = -200, integratedLufs = -200;
    float truePeakDb = -200, loudnessRange = -200;
};

class AnalysisEngine final {
public:
    AnalysisEngine();
    ~AnalysisEngine();
    AnalysisEngine(const AnalysisEngine&) = delete;
    AnalysisEngine& operator=(const AnalysisEngine&) = delete;
    // These four methods belong to one analysis worker. An empty right span mirrors mono.
    bool prepare(double sampleRate);
    void setDemand(std::uint32_t visible);
    bool setScope(const ScopeSettings& settings);
    void setScopeChannel(ScopeChannel);
    void process(std::span<const float> left, std::span<const float> right,
                 std::int64_t firstSample, std::uint64_t epoch, std::span<const float> scopeTrigger = {});
    void publish();
    // Safe on a concurrent renderer; a held snapshot stays immutable.
    std::shared_ptr<const AnalysisSnapshot> snapshot() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    AtomicSharedPtr<const AnalysisSnapshot> frame;
};
}
