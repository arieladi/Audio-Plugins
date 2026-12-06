#pragma once
#include "Curves.h"
#include "Parameters.h"
#include <juce_dsp/juce_dsp.h>
namespace adiclip
{
struct Biquad
{
    std::array<double, 5> c{1, 0, 0, 0, 0};
    std::array<std::array<double, 2>, 2> z{};
    void coefficients(const juce::dsp::IIR::Coefficients<double>::Ptr &p)
    {
        const auto *v = p->getRawCoefficients();
        const auto order = p->getFilterOrder();
        c = order == 1 ? std::array<double, 5>{v[0], v[1], 0, v[2], 0}
                       : std::array<double, 5>{v[0], v[1], v[2], v[3], v[4]};
    }
    void process(float* samples, size_t count, size_t channel) noexcept
    {
        auto [z1, z2] = z[channel];
        const auto [b0, b1, b2, a1, a2] = c;
        for (size_t i = 0; i < count; ++i)
        {
            const double x = samples[i];
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            samples[i] = static_cast<float>(y);
        }
        z[channel] = {z1, z2};
    }
    void snap() noexcept
    {
        for (auto &s : z)
            for (auto &x : s)
                if (std::abs(x) <= double(1e-8f))
                    x = 0;
    }
    void reset() noexcept { z = {}; }
};
struct SplitFilter
{
    double g = 0, h = 1;
    static constexpr double r = 1.4142135623730951;
    std::array<std::array<double, 4>, 2> z{};
    void frequency(double f, double sr) noexcept
    {
        g = std::tan(juce::MathConstants<double>::pi * f / sr);
        h = 1 / (1 + r * g + g * g);
    }
    template<int Type> double tick(double x, int ch) noexcept
    {
        auto &s = z[(size_t)ch];
        double hi = (x - (r + g) * s[0] - s[1]) * h;
        double band = s[0] + g * hi;
        s[0] = band + g * hi;
        double lo = band * g + s[1];
        s[1] = lo + band * g;
        if constexpr (Type == 2)
            return (lo - band * r) + hi;
        hi = ((Type == 0 ? lo : hi) - (r + g) * s[2] - s[3]) * h;
        band = s[2] + g * hi;
        s[2] = band + g * hi;
        lo = band * g + s[3];
        s[3] = lo + band * g;
        return Type == 0 ? lo : hi;
    }
    void reset() noexcept { z = {}; }
    void snap() noexcept
    {
        for (auto &s : z)
            for (auto &x : s)
                if (std::abs(x) <= double(1e-8f))
                    x = 0;
    }
};
class ColourStage
{
  public:
    bool dcEnabled = true;
    float inputPeak = 0;
    void prepare(double sr);
    void reset() noexcept;
    void process(juce::dsp::AudioBlock<float> block, int mode, float soften, float threshold,
                 bool multiband) noexcept;

  private:
    Biquad dc, hp30, peak, shelf, hp100;
    template <int M> void run(juce::dsp::AudioBlock<float> b, float k, float t, bool multiband) noexcept;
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
    std::array<bool, 5> dcHistory() const noexcept;
    void setDcHistory(const std::array<bool, 5> &h) noexcept;

  private:
    std::unique_ptr<juce::dsp::Oversampling<float>> oversampler;
    juce::dsp::DryWetMixer<float> mixer{128};
    ColourStage full;
    std::array<ColourStage, 4> colour;
    // Each half shares its first crossover and phase correction before
    // branching into the final low/high filters.
    std::array<std::array<SplitFilter, 4>, 2> split;
    std::array<juce::AudioBuffer<float>, 4> bands;
    juce::AudioBuffer<float> original, bandDry;
    juce::SmoothedValue<float> inputGain{1.f}, outputGain{1.f};
    std::array<float, 3> lastFrequency{-1, -1, -1};
    double rate = 48000, highRate = 48000;
    int latencySamples = 0;
    void updateCrossovers(const Values &v);
    template<int Half> void splitPair(juce::dsp::AudioBlock<float> input) noexcept;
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
