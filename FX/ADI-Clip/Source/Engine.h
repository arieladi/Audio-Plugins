#pragma once
#include "ClipRouting.h"
#include "ClipShapes.h"
#include "Parameters.h"
#include <juce_dsp/juce_dsp.h>
namespace adiclip
{
class ColourStage
{
  public:
    float inputPeak = 0;
    shapes::ShapeState state;
    void prepare(double sr, int channels);
    void reset() noexcept;
    void process(juce::dsp::AudioBlock<float> block, int mode, float soften, float thresholdDb,
                 bool multiband) noexcept;
};
// What a quality bank hands to the next one: the single-band shaper, the four
// band shapers, and the routing.
struct History
{
    std::array<shapes::ShapeState, 5> shapes;
    routing::RoutingState routing;
};
class Bank
{
  public:
    float clippedDb = 0;
    void prepare(double sr, int block, int factor, bool offline, int channels);
    void reset(const Values &v);
    void settleGain(const Values &v) noexcept
    {
        inputGain.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(v[input]));
        outputGain.setCurrentAndTargetValue(juce::Decibels::decibelsToGain(v[output]));
    }
    void process(juce::AudioBuffer<float> &b, const Values &v, bool forceBypass);
    int latency() const noexcept { return latencySamples; }
    History history() const noexcept;
    void adoptHistory(const History &h) noexcept;

  private:
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler;
    routing::RoutingState routes;
    ColourStage full;
    std::array<ColourStage, 4> colour;
    std::array<juce::AudioBuffer<float>, 4> bands;
    juce::AudioBuffer<float> beforeShaping, bandDry, dry;
    // The input delayed by the reported latency (one ring per channel).
    juce::AudioBuffer<float> dryRing;
    int dryRingPosition = 0;
    juce::SmoothedValue<float> inputGain{1.f}, outputGain{1.f};
    double rate = 48000, highRate = 48000;
    int latencySamples = 0;
    void delayDry(int channels, int samples) noexcept;
};
class Engine
{
  public:
    void prepare(double sr, int maxBlock, const Values &v, bool offline, int channels);
    void reset(const Values &v);
    int select(const Values &v, bool offline);
    void process(juce::AudioBuffer<float> &buffer, const Values &v, bool forceBypass = false);
    int latency() const noexcept { return banks[(size_t)active].latency(); }
    float clippedDb() const noexcept { return banks[(size_t)active].clippedDb; }
    // At high session rates, bound real-time channel/filter work. Export and
    // explicitly unrestricted playback retain the authored factor.
    static int qualityIndex(double rate, bool exporting, bool automatic, bool fourBands, int requested) noexcept
    {
        int index = juce::jlimit(0, 5, requested);
        if (exporting || !automatic || rate < 88200.) return index;
        const double ceilingHz = fourBands ? 768000. : 3072000.;
        while (index > 0 && rate * (1 << index) > ceilingHz)
            --index;
        return index;
    }
    double sessionRate() const noexcept { return hostRate.load(std::memory_order_relaxed); }
    void setPlaybackCeiling(bool enabled) noexcept { automatic.store(enabled, std::memory_order_relaxed); }
    int bankFor(const Values &v, bool exporting) const noexcept
    {
        const int requested = static_cast<int>(v[exporting ? offline : online]);
        return (exporting ? 6 : 0) + qualityIndex(hostRate.load(std::memory_order_relaxed), exporting,
            automatic.load(std::memory_order_relaxed), v[multi] > .5f, requested);
    }
    int latencyFor(const Values &v, bool exporting) const noexcept
    {
        return reportedLatency[static_cast<std::size_t>(bankFor(v, exporting))].load(std::memory_order_relaxed);
    }
    int capacity() const noexcept { return maximumBlock; }

  private:
    std::atomic<double> hostRate{48000.};
    std::atomic<bool> automatic{true};
    std::array<std::atomic<int>, 12> reportedLatency{};
    std::array<Bank, 12> banks;
    int active = 1, maximumBlock = 512;
    bool hasProcessed = false;
};
} // namespace adiclip
