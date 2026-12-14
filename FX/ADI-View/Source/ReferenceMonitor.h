#pragma once

#include "SpectrumListen.h"
#include "MeterFilterWarmup.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <atomic>
#include <array>
#include <cstdint>
#include <memory>

namespace adi::view
{
struct MonitorOptions
{
    enum class Mode { stereo, mono, side };
    Mode mode = Mode::stereo;
    bool band = false;
    int low = 2000, high = 5000;

    void constrain() noexcept;
    static const char* name(Mode) noexcept;
};

enum class MeterSolo { stereo, left, right, mid, side };

// The editor publishes a complete selection. Filter and ramp state belong to the audio thread.
class ReferenceMonitor
{
public:
    explicit ReferenceMonitor(bool receiver=true);
    struct Selection
    {
        std::uint64_t bits{};
        MeterSolo meterSolo() const noexcept { return static_cast<MeterSolo>((bits >> 59u) % 5u); }
        int filterListen() const noexcept { return static_cast<int>((bits >> 59u) / 5u) - 1; }
        bool localListen() const noexcept { return (bits >> 59u) != 0; }
    };
    Selection selection() const noexcept { return {desired.load(std::memory_order_relaxed)}; }
    void requestMeterWeights(unsigned visible) noexcept { visibleWeights.store(visible & 7u,std::memory_order_relaxed); }
    void primeMeter(const juce::AudioBuffer<float>&,bool offline,Selection) noexcept;
    void setMeterListen(MeterSolo, int weighting) noexcept; // -1 bypass, 0 flat, 1 A, 2 C, 3 K
    void setMeterSolo(MeterSolo solo) noexcept { setMeterListen(solo,-1); }
    void configure(MonitorOptions) noexcept;
    void listenTo(int centreHz, int widthStep) noexcept;
    void releaseListen() noexcept;
    void clearSelection() noexcept;
    void readSelection(MonitorOptions&) const noexcept;
    void prepare(double newRate) noexcept;
    void resetAudio() noexcept;
    void process(juce::AudioBuffer<float>& audio, bool offline, Selection) noexcept;
    void process(juce::AudioBuffer<float>& audio, bool offline) noexcept { process(audio, offline, selection()); }
private:
    struct Ramp
    {
        double value{}, target{}, increment{};
        int left{};
        void to(double destination, int duration) noexcept;
        double next() noexcept;
    };
    struct Section
    {
        double a1{}, a2{}, a3{}, damping{};
        double ic1[2]{}, ic2[2]{};
        double apply(double input, int channel, bool highpass) noexcept;
    };
    void processReference(juce::AudioBuffer<float>&, std::uint64_t) noexcept;
    void resetReferenceAudio() noexcept;
    void update(std::uint64_t) noexcept;
    void updateFilters() noexcept;
    void tuneEdge(int index, double dest) noexcept;
    struct MeterState
    {
        MeterSolo solo = MeterSolo::stereo;
        int filter = -1;
        bool active() const noexcept { return filter >= 0 || solo != MeterSolo::stereo; }
        bool operator==(const MeterState&) const = default;
    };
    unsigned touchedMeterWeights(Selection) const noexcept;
    static std::pair<double,double> foldMeter(double l, double r, bool stereoBus, MeterSolo solo) noexcept;
    std::pair<double,double> stepMeterFilter(int filterIdx, double inL, double inR, bool stereoBus) noexcept;
    std::pair<double,double> stepReferenceSample(double inL, double inR, bool stereoBus) noexcept;

    static constexpr unsigned listenShift = 33;
    static constexpr std::uint64_t referenceMask = (std::uint64_t{1} << listenShift) - 1;
    static constexpr std::uint64_t spectrumMask = ((std::uint64_t{1} << 26u) - 1u) << listenShift;
    static_assert(listenShift + 26u == 59u);
    void publish(std::uint64_t bits, std::uint64_t preserve) noexcept;
    std::atomic<std::uint64_t> desired{};
    SpectrumListen listen;
    using MeterFilter = adi::dsp::StereoMeterWeighting;
    struct FilterBank {
        std::array<MeterFilter,4> filter;
        std::array<MeterFilterWarmup,3> warmup;
        std::array<std::array<MeterFilter::History,2>,4> history{};
    };
    std::unique_ptr<FilterBank> weights;
    std::atomic<unsigned> visibleWeights{};
    unsigned warmWeights{};
    int previousAudition = -1;
    std::array<int,4> drainSamples{};
    MeterState meterCurrent{}, meterPrevious{};
    int meterFadeLeft{}, meterFadeTotal{};
    bool meterFromReference{};
    std::uint64_t used{};
    double rate{};
    Ramp same, cross, wet;
    std::array<Section,6> section{};
    double edge[2]{}, goal[2]{}, ratio[2]{};
    int steps[2]{}, countdown{};
    bool bandBusy{};
};
}
