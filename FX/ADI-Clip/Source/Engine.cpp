#include "Engine.h"
namespace adiclip
{
void ColourStage::prepare(double sr)
{
    using C = juce::dsp::IIR::Coefficients<double>;
    dc.coefficients(C::makeFirstOrderHighPass(sr, 10));
    hp30.coefficients(C::makeFirstOrderHighPass(sr, 30));
    peak.coefficients(C::makePeakFilter(sr, 7500, .78, std::pow(10., -.05)));
    shelf.coefficients(C::makeHighShelf(sr, 10000, .7, std::pow(10., .1)));
    hp100.coefficients(C::makeFirstOrderHighPass(sr, 100));
    reset();
}
void ColourStage::reset() noexcept
{
    dc.reset();
    hp30.reset();
    peak.reset();
    shelf.reset();
    hp100.reset();
}
template <int M>
void ColourStage::run(juce::dsp::AudioBlock<float> b, float k, float t, bool multiband) noexcept
{
    if constexpr (M < 2)
        dcEnabled = false;
    for (size_t ch = 0; ch < b.getNumChannels(); ++ch)
    {
        auto *p = b.getChannelPointer(ch);
        const auto count = b.getNumSamples();
        if constexpr (M == 3)
            if (!multiband)
            {
                hp30.process(p, count, ch);
                peak.process(p, count, ch);
                shelf.process(p, count, ch);
            }
        if constexpr (M == 6)
            if (!multiband)
                hp100.process(p, count, ch);
        for (size_t i = 0; i < count; ++i)
            p[i] = shape<M>(p[i], k, t);
        if (dcEnabled)
            dc.process(p, count, ch);
    }
    dc.snap();
    hp30.snap();
    peak.snap();
    shelf.snap();
    hp100.snap();
}
void ColourStage::process(juce::dsp::AudioBlock<float> b, int m, float s, float t, bool multi) noexcept
{
    const auto extent = b.findMinAndMax();
    inputPeak = juce::jmax(std::abs(extent.getStart()), std::abs(extent.getEnd()));
    const float k = 1.f - s / 100.f;
    switch (m)
    {
    case 0:
        run<0>(b, k, t, multi);
        break;
    case 1:
        run<1>(b, k, t, multi);
        break;
    case 2:
        run<2>(b, k, t, multi);
        break;
    case 3:
        run<3>(b, k, t, multi);
        break;
    case 4:
        run<4>(b, k, t, multi);
        break;
    case 5:
        run<5>(b, k, t, multi);
        break;
    case 6:
        run<6>(b, k, t, multi);
        break;
    default:
        run<7>(b, k, t, multi);
        break;
    }
}
void Bank::prepare(double sr, int maximum, int exponent, bool offline, int channels)
{
    rate = sr;
    highRate = sr * (1 << exponent);
    const int highBlock = maximum * (1 << exponent);
    oversampler = std::make_unique<juce::dsp::Oversampling<float>>((size_t)channels);
    oversampler->clearOversamplingStages();
    for (int stage = 0; stage < exponent; ++stage)
    {
        const float first = stage == 0 ? .5f : 1.f;
        oversampler->addOversamplingStage(
            juce::dsp::Oversampling<float>::filterHalfBandFIREquiripple, (offline ? .10f : .12f) * first,
            (offline ? -90.f : -70.f) + (offline ? 10.f : 8.f) * stage, (offline ? .12f : .15f) * first,
            (offline ? -75.f : -60.f) + (offline ? 10.f : 8.f) * stage);
    }
    if (exponent == 0)
        oversampler->addDummyOversamplingStage();
    oversampler->setUsingIntegerLatency(true);
    oversampler->initProcessing((size_t)maximum);
    latencySamples = (int)std::lround(oversampler->getLatencyInSamples());
    mixer.setMixingRule(juce::dsp::DryWetMixingRule::linear);
    mixer.prepare({sr, (juce::uint32)maximum, (juce::uint32)channels});
    mixer.setWetLatency((float)latencySamples);
    for (auto &b : bands)
        b.setSize(channels, highBlock);
    original.setSize(channels, highBlock);
    bandDry.setSize(channels, highBlock);
    full.prepare(highRate);
    for (auto &c : colour)
        c.prepare(highRate);
    inputGain.reset(highRate, .01);
    outputGain.reset(rate, .01);
    lastFrequency = {-1, -1, -1};
}
void Bank::reset(const Values &v)
{
    oversampler->reset();
    full.reset();
    for (auto &c : colour)
        c.reset();
    for (auto &a : split)
        for (auto &f : a)
            f.reset();
    inputGain.reset(highRate, .01);
    outputGain.reset(rate, .01);
    mixer.setWetMixProportion(v[bypass] > .5f ? 0.f : v[mix] * .01f);
    mixer.reset();
    updateCrossovers(v);
}
std::array<bool, 5> Bank::dcHistory() const noexcept
{
    return {full.dcEnabled, colour[0].dcEnabled, colour[1].dcEnabled, colour[2].dcEnabled,
            colour[3].dcEnabled};
}
void Bank::setDcHistory(const std::array<bool, 5> &h) noexcept
{
    full.dcEnabled = h[0];
    for (int b = 0; b < 4; ++b)
        colour[b].dcEnabled = h[b + 1];
}
void Bank::updateCrossovers(const Values &v)
{
    const std::array<float, 3> f{v[mid], v[high], v[low]};
    if (f == lastFrequency)
        return;
    for (size_t half = 0; half < split.size(); ++half)
    {
        auto& stages = split[half];
        stages[0].frequency(f[0], highRate);
        stages[1].frequency(f[1 + half], highRate);
        for (size_t index : {2u, 3u})
            stages[index].frequency(f[2 - half], highRate);
    }
    lastFrequency = f;
}
template<int Half> void Bank::splitPair(juce::dsp::AudioBlock<float> inputBlock) noexcept
{
    auto& stages = split[Half];
    for (size_t ch = 0; ch < inputBlock.getNumChannels(); ++ch)
    {
        const auto channel = static_cast<int>(ch);
        const auto* source = inputBlock.getChannelPointer(ch);
        auto* lower = bands[2 * Half].getWritePointer(channel);
        auto* upper = bands[2 * Half + 1].getWritePointer(channel);
        for (size_t frame = 0; frame < inputBlock.getNumSamples(); ++frame)
        {
            const double splitSample = stages[0].template tick<Half>(source[frame], channel);
            const double aligned = stages[1].template tick<2>(splitSample, channel);
            lower[frame] = static_cast<float>(stages[2].template tick<0>(aligned, channel));
            upper[frame] = static_cast<float>(stages[3].template tick<1>(aligned, channel));
        }
    }
    for (auto& stage : stages)
        stage.snap();
}
void Bank::process(juce::AudioBuffer<float> &buffer, const Values &v, bool forceBypass)
{
    clippedDb = 0;
    auto block = juce::dsp::AudioBlock<float>(buffer);
    mixer.setWetMixProportion(forceBypass || v[bypass] > .5f ? 0.f : v[mix] * .01f);
    mixer.pushDrySamples(block);
    auto up = oversampler->processSamplesUp(block);
    const int n = (int)up.getNumSamples();
    const auto channels = up.getNumChannels();
    if (v[midSide] != 0 && channels == 2)
    {
        const float a = -v[midSide] * .01f;
        auto *l = up.getChannelPointer(0);
        auto *r = up.getChannelPointer(1);
        for (int i = 0; i < n; ++i)
        {
            const float x = l[i], y = r[i];
            l[i] = x + a * y;
            r[i] = y + a * x;
        }
    }
    const float in = juce::Decibels::decibelsToGain(v[input]);
    inputGain.setTargetValue(in);
    outputGain.setTargetValue(juce::Decibels::decibelsToGain(v[output]));
    if (v[multi] > .5f)
    {
        updateCrossovers(v);
        bool anySolo = false;
        for (int b = 0; b < 4; ++b)
            anySolo |= v[solo + b] > .5f;
        splitPair<0>(up);
        splitPair<1>(up);
        if (v[delta] > .5f)
            for (size_t ch = 0; ch < channels; ++ch)
            {
                auto *d = original.getWritePointer((int)ch);
                for (int i = 0; i < n; ++i)
                    d[i] = ((bands[0].getSample((int)ch, i) + bands[1].getSample((int)ch, i)) +
                            bands[2].getSample((int)ch, i)) +
                           bands[3].getSample((int)ch, i);
            }
        for (int b = 0; b < 4; ++b)
        {
            auto band = juce::dsp::AudioBlock<float>(bands[b])
                            .getSubsetChannelBlock(0, channels)
                            .getSubBlock(0, (size_t)n);
            if (v[bandBypass + b] < .5f)
            {
                const float wet = v[bandMix + b] * .01f;
                if (wet != 1)
                    for (size_t ch = 0; ch < channels; ++ch)
                        bandDry.copyFrom((int)ch, 0, bands[b], (int)ch, 0, n);
                const float bandGain = juce::Decibels::decibelsToGain(v[bandInput + b]) * in;
                if (bandGain != 1)
                    band.multiplyBy(bandGain);
                colour[b].process(band, (int)v[bandMode + b], v[bandSoften + b], 1, true);
                clippedDb = juce::jmax(clippedDb, juce::Decibels::gainToDecibels(colour[b].inputPeak));
                if (v[bandOutput + b] != 0)
                    band.multiplyBy(juce::Decibels::decibelsToGain(v[bandOutput + b]));
                if (wet != 1)
                    for (size_t ch = 0; ch < channels; ++ch)
                    {
                        auto *p = band.getChannelPointer(ch);
                        const auto *d = bandDry.getReadPointer((int)ch);
                        for (int i = 0; i < n; ++i)
                            p[i] = wet * p[i] + (1 - wet) * d[i];
                    }
            }
            if (anySolo && v[solo + b] < .5f)
                band.clear();
        }
        for (size_t ch = 0; ch < channels; ++ch)
        {
            auto *p = up.getChannelPointer(ch);
            for (int i = 0; i < n; ++i)
                p[i] = ((bands[0].getSample((int)ch, i) + bands[1].getSample((int)ch, i)) +
                        bands[2].getSample((int)ch, i)) +
                       bands[3].getSample((int)ch, i);
        }
    }
    else
    {
        up.multiplyBy(inputGain);
        if (v[delta] > .5f)
            for (size_t ch = 0; ch < channels; ++ch)
                juce::FloatVectorOperations::copy(original.getWritePointer((int)ch), up.getChannelPointer(ch),
                                                  n);
        full.process(up, (int)v[mode], v[soften], juce::Decibels::decibelsToGain(v[threshold]), false);
        clippedDb = juce::jmax(0.f, juce::Decibels::gainToDecibels(full.inputPeak) - v[threshold]);
    }
    if (v[delta] > .5f)
        for (size_t ch = 0; ch < channels; ++ch)
            juce::FloatVectorOperations::subtract(up.getChannelPointer(ch), original.getReadPointer((int)ch),
                                                  n);
    oversampler->processSamplesDown(block);
    block.multiplyBy(outputGain);
    if (v[guard] > .5f)
    {
        const float gain = juce::Decibels::decibelsToGain(v[ceiling]);
        for (size_t ch = 0; ch < channels; ++ch)
        {
            auto *p = block.getChannelPointer(ch);
            for (size_t i = 0; i < block.getNumSamples(); ++i)
                p[i] = bounded(p[i], -1, 1) * gain;
        }
    }
    mixer.mixWetSamples(block);
    for (size_t ch = 0; ch < channels; ++ch)
    {
        auto *p = block.getChannelPointer(ch);
        for (size_t i = 0; i < block.getNumSamples(); ++i)
            p[i] = bounded(p[i], -1.4125375747680664f, 1.4125375747680664f);
    }
}
void Engine::prepare(double sr, int maximum, const Values &v, bool exportMode, int channels)
{
    // A host re-prepare changes buffers and filters, not the processing history.
    // Unused quality banks must not reintroduce their initial DC policy or gains.
    const auto history = banks[active].dcHistory();
    hostRate.store(sr, std::memory_order_relaxed);
    maximumBlock = juce::jmax(32, maximum);
    for (int i = 0; i < 12; ++i)
    {
        banks[i].prepare(sr, maximumBlock, i % 6, i >= 6, channels);
        reportedLatency[static_cast<std::size_t>(i)].store(banks[i].latency(), std::memory_order_relaxed);
        banks[i].reset(v);
        if (hasProcessed)
        {
            banks[i].setDcHistory(history);
            banks[i].settleGain(v);
        }
    }
    active = bankFor(v, exportMode);
}
void Engine::reset(const Values &v)
{
    for (auto &b : banks)
        b.reset(v);
}
int Engine::select(const Values &v, bool exportMode)
{
    const int next = bankFor(v, exportMode);
    if (next != active)
    {
        auto h = banks[active].dcHistory();
        banks[next].setDcHistory(h);
        banks[next].settleGain(v);
        banks[next].reset(v);
        active = next;
    }
    return latency();
}
void Engine::process(juce::AudioBuffer<float> &b, const Values &v, bool forceBypass)
{
    banks[active].process(b, v, forceBypass);
    hasProcessed = true;
}
} // namespace adiclip
